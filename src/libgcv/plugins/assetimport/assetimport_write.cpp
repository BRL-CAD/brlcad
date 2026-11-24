/*                A S S I M P _ W R I T E . C P P
 * BRL-CAD
 *
 * Copyright (c) 2022-2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 *
 * This library is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this file; see the file named COPYING for more
 * information.
 */
/** @file assetimport_write.cpp
 *
 * GCV logic for exporting geometry using the Open Asset Import Library:
 * https://github.com/assimp/assimp
 *
 */

#include "common.h"

#include <exception>
#include <map>
#include <sstream>
#include <string>
#include <vector>
#include <unordered_map>

#include "gcv.h"
#include "raytrace.h"

/* assimp headers */
#include <assimp/scene.h>
#include <assimp/metadata.h>
#include <assimp/Exporter.hpp>
#include <assimp/DefaultIOSystem.h>

class pbrt_io_system : public Assimp::IOSystem {
public:
    explicit pbrt_io_system(const std::string &dest_path) :
	destination(dest_path), parent(Assimp::DefaultIOSystem::absolutePath(dest_path))
    {}

    bool Exists(const char *path) const override
    {
	return filesystem.Exists(path);
    }

    char getOsSeparator() const override
    {
	return filesystem.getOsSeparator();
    }

    Assimp::IOStream *Open(const char *path, const char *mode = "rb") override
    {
	/* Assimp 5.3.1 opens the parent directory as the scene file;
	 * newer exporters open the complete destination.  Correct only
	 * that legacy write request, preserving companion asset paths. */
	if (BU_STR_EQUAL(path, parent.c_str()) && mode && mode[0] == 'w')
	    path = destination.c_str();
	return filesystem.Open(path, mode);
    }

    void Close(Assimp::IOStream *stream) override
    {
	filesystem.Close(stream);
    }

    bool CreateDirectory(const std::string &path) override
    {
	return filesystem.CreateDirectory(path);
    }

private:
    Assimp::DefaultIOSystem filesystem;
    const std::string destination;
    const std::string parent;
};

typedef struct assetimport_write_options {
    char* format;
    const char* model_workaround;       /* once gcv can specify models to convert, this should go away */
} assetimport_write_options_t;

static const struct bu_arg_option assetimport_write_options[] = {
    BU_ARG_VALUE(NULL, "format", assetimport_write_options_t, format,
	BU_ARG_VALUE_STRING, BU_ARG_REQUIRED, "string", "Specify the output file format"),
    BU_ARG_VALUE(NULL, "model", assetimport_write_options_t, model_workaround,
	BU_ARG_VALUE_STRING, BU_ARG_REQUIRED, "string", "Specify a single object to convert"),
    BU_ARG_OPTION_NULL
};

static const struct bu_arg_schema assetimport_write_schema = {
    "assetimport-write", "AssetImport writer options", assetimport_write_options, NULL,
    BU_ARG_PARSE_INTERSPERSED, BU_ARG_SCHEMA_CONSTRAINTS(NULL, NULL)
};

typedef struct assetimport_write_state {
    const struct gcv_opts *gcv_options;
    assetimport_write_options_t* assetimport_write_options;

    struct db_i *dbip;
    struct model *the_model;
    struct bu_list *vlfree;

    aiScene* scene;                     /* generated scene to be exported */
    std::vector<aiNode*> children;      /* dynamically keeps track of children while walking */
    std::vector<aiMesh*> meshes;        /* dynamically keeps track of bot meshes while walking */
    std::vector<aiMaterial*> mats;      /* dynamically keeps track of materials (shaders) */
    std::unordered_map<std::string, size_t> mat_names;     /* maps material to vector index */
    assetimport_write_state() {
	gcv_options = NULL;
	assetimport_write_options = NULL;
	dbip = NULL;
	the_model = NULL;
	vlfree = NULL;
	scene = NULL;
	children = {};
	meshes = {};
	mats = {};
	mat_names = {};
    }
} assetimport_write_state_t;

static char*
strip_at_char(char* str, char token)
{
    char* ret = strrchr(str, token);
    if (ret)
	return &ret[1];

    return NULL;
}

static bool
validate_assimp_scene(const aiScene *scene)
{
    if (!scene) {
	bu_log("ERROR: Assimp export scene is NULL\n");
	return false;
    }

    if (!scene->mRootNode) {
	bu_log("ERROR: Assimp export scene has no root node\n");
	return false;
    }

    if (scene->mNumMeshes && !scene->mMeshes) {
	bu_log("ERROR: Assimp export scene has mesh count but no mesh array\n");
	return false;
    }

    for (unsigned int mi = 0; mi < scene->mNumMeshes; mi++) {
	const aiMesh *mesh = scene->mMeshes[mi];
	if (!mesh) {
	    bu_log("ERROR: Assimp export scene mesh[%u] is NULL\n", mi);
	    return false;
	}
	if (mesh->mMaterialIndex >= scene->mNumMaterials) {
	    bu_log("ERROR: Assimp export mesh[%u] references material %u, but only %u material(s) exist\n",
		    mi, mesh->mMaterialIndex, scene->mNumMaterials);
	    return false;
	}
	if (mesh->mNumVertices && !mesh->mVertices) {
	    bu_log("ERROR: Assimp export mesh[%u] has vertex count but no vertex array\n", mi);
	    return false;
	}
	if (mesh->mNumFaces && !mesh->mFaces) {
	    bu_log("ERROR: Assimp export mesh[%u] has face count but no face array\n", mi);
	    return false;
	}
    }

    if (scene->mNumMaterials && !scene->mMaterials) {
	bu_log("ERROR: Assimp export scene has material count but no material array\n");
	return false;
    }

    for (unsigned int mi = 0; mi < scene->mNumMaterials; mi++) {
	const aiMaterial *mat = scene->mMaterials[mi];
	if (!mat) {
	    bu_log("ERROR: Assimp export material[%u] is NULL\n", mi);
	    return false;
	}
	if (mat->mNumProperties && !mat->mProperties) {
	    bu_log("ERROR: Assimp export material[%u] has property count but no property array\n", mi);
	    return false;
	}
	for (unsigned int pi = 0; pi < mat->mNumProperties; pi++) {
	    const aiMaterialProperty *prop = mat->mProperties[pi];
	    if (!prop) {
		bu_log("ERROR: Assimp export material[%u] property[%u] is NULL\n", mi, pi);
		return false;
	    }
	    if (prop->mKey.length >= sizeof(prop->mKey.data)) {
		bu_log("ERROR: Assimp export material[%u] property[%u] has invalid key length %u\n",
			mi, pi, prop->mKey.length);
		return false;
	    }
	    if (prop->mKey.data[prop->mKey.length] != '\0') {
		bu_log("ERROR: Assimp export material[%u] property[%u] key is not NUL terminated\n", mi, pi);
		return false;
	    }
	    if (prop->mDataLength && !prop->mData) {
		bu_log("ERROR: Assimp export material[%u] property[%u] has data length but no data\n", mi, pi);
		return false;
	    }
	}
    }

    return true;
}

static void
nmg_to_assetimport(struct nmgregion *r, const struct db_full_path *pathp, struct db_tree_state* tsp, void *client_data)
{
    assetimport_write_state_t* const pstate = (assetimport_write_state_t*)client_data;
    struct model* m;
    struct shell *s;
    struct vertex *v;
    struct bu_ptbl verts = BU_PTBL_INIT_ZERO;
    struct bu_ptbl norms = BU_PTBL_INIT_ZERO;
    std::vector<aiFace> faces = {};
    aiMesh* curr_mesh = new aiMesh();
    aiNode* curr_node = new aiNode();
    size_t numverts = 0;		                /* Number of vertices to output */
    size_t i;

    NMG_CK_REGION(r);
    RT_CK_FULL_PATH(pathp);
    m = r->m_p;
    NMG_CK_MODEL(m);

    /* triangulate model */
    nmg_triangulate_model(m, pstate->vlfree, &pstate->gcv_options->calculational_tolerance);

    /* list all vertices in result */
    nmg_vertex_tabulate(&verts, &r->l.magic, pstate->vlfree);

    /* Get number of vertices */
    numverts = BU_PTBL_LEN(&verts);

    /* get list of vertexuse normals */
    nmg_vertexuse_normal_tabulate(&norms, &r->l.magic, pstate->vlfree);

    /* Prelim check all vertices */
    for (i = 0; i < numverts; i++) {
	v = (struct vertex *)BU_PTBL_GET(&verts, i);
	NMG_CK_VERTEX(v);
    }

    /* Check triangles, storing vert and face data */
    curr_mesh->mVertices = new aiVector3D[numverts];
    for (BU_LIST_FOR(s, shell, &r->s_hd)) {
	struct faceuse *fu;

	NMG_CK_SHELL(s);

	for (BU_LIST_FOR(fu, faceuse, &s->fu_hd)) {
	    struct loopuse *lu;

	    NMG_CK_FACEUSE(fu);

	    if (fu->orientation != OT_SAME)
		continue;

	    for (BU_LIST_FOR(lu, loopuse, &fu->lu_hd)) {
		struct edgeuse *eu;
		int vert_count=0;
		aiFace curr_face;
		curr_face.mIndices = new unsigned int[3];

		NMG_CK_LOOPUSE(lu);

		if (BU_LIST_FIRST_MAGIC(&lu->down_hd) != NMG_EDGEUSE_MAGIC) {
		    continue;
		}

		/* check vertex numbers for each triangle */
		for (BU_LIST_FOR(eu, edgeuse, &lu->down_hd)) {
		    size_t loc;
		    NMG_CK_EDGEUSE(eu);

		    v = eu->vu_p->v_p;
		    NMG_CK_VERTEX(v);

		    loc = bu_ptbl_locate(&verts, (long *)v);
		    if ((long)loc < 0 || loc >= numverts) {
			/* TODO I dont think we ever actually get here, but if we do
			 * handle the mismatch without a full stop
			 */
			bu_ptbl_free(&verts);
			bu_log("ERROR: bad vertex location (%zu)!\n", loc);
			delete curr_mesh;
			delete curr_node;
			return;
		    }

		    /* store vertex data and match index to face data */
		    curr_face.mIndices[vert_count] = loc;
		    curr_mesh->mVertices[loc].x = v->vg_p->coord[0] * pstate->gcv_options->scale_factor;
		    curr_mesh->mVertices[loc].y = v->vg_p->coord[1] * pstate->gcv_options->scale_factor;
		    curr_mesh->mVertices[loc].z = v->vg_p->coord[2] * pstate->gcv_options->scale_factor;
		    vert_count++;
		}

		// TODO ai handles polygons
		if (vert_count > 3) {
		    bu_ptbl_free(&verts);
		    bu_log("ERROR: LU is not a triangle -- ");
		    bu_log("lu %p has %d vertices!\n", (void *)lu, vert_count);
		    return;
		} else if (vert_count < 3) {     // TODO same here
		    continue;
		}

		/* if we have a triangle, we're good to add the face */
		curr_face.mNumIndices = 3;
		/* it may be worth for time complexity allocating faces to a worst
		 * case 'numverts' up-front rather than using push_back
		 */
		faces.push_back(curr_face);
	    }
	}
    }

    /* generate mesh */
    char fallback_region_name[64] = {0};
    char *path_name = db_path_to_string(pathp);
    char *region_name = strip_at_char(path_name, '/');
    if (!region_name) {
	snprintf(fallback_region_name, sizeof(fallback_region_name), "region_%zu", pstate->meshes.size());
	region_name = fallback_region_name;
    }
    curr_mesh->mName = aiString(region_name);
    curr_mesh->mPrimitiveTypes |= aiPrimitiveType_TRIANGLE;
    curr_mesh->mNumVertices = numverts;
    curr_mesh->mNumFaces = faces.size();

    /* add faces to mesh */
    curr_mesh->mFaces = new aiFace[faces.size()];     /* convert vector to arr */
    for (i = 0; i < faces.size(); i++) {
	curr_mesh->mFaces[i] = faces[i];
    }

    /* add normals to mesh */
    size_t numnorms = BU_PTBL_LEN(&norms);
    if (numnorms == numverts) {
	curr_mesh->mNormals = new aiVector3D[numnorms];
	for (i = 0; i < numnorms; i++) {
	    struct vertexuse_a_plane *va;

	    va = (struct vertexuse_a_plane *)BU_PTBL_GET(&norms, i);
	    NMG_CK_VERTEXUSE_A_PLANE(va);

	    curr_mesh->mNormals[i].x = va->N[0] * pstate->gcv_options->scale_factor;
	    curr_mesh->mNormals[i].y = va->N[1] * pstate->gcv_options->scale_factor;
	    curr_mesh->mNormals[i].z = va->N[2] * pstate->gcv_options->scale_factor;
	}
    }

    /* set color data at mesh level */
    curr_mesh->mColors[0] = new aiColor4D[numverts]();
    /* default color is white */
    for (size_t ci = 0; ci < numverts; ci++) {
	curr_mesh->mColors[0][ci].r = 1;
	curr_mesh->mColors[0][ci].g = 1;
	curr_mesh->mColors[0][ci].b = 1;
	curr_mesh->mColors[0][ci].a = 1;
    }
    if (tsp->ts_mater.ma_color_valid) {
	for (size_t ci = 0; ci < numverts; ci++) {
	    curr_mesh->mColors[0][ci].r = tsp->ts_mater.ma_color[0];
	    curr_mesh->mColors[0][ci].g = tsp->ts_mater.ma_color[1];
	    curr_mesh->mColors[0][ci].b = tsp->ts_mater.ma_color[2];
	}
    }

    /* set material data using shader string */
    if (tsp->ts_mater.ma_shader) {
	std::string raw_shader(tsp->ts_mater.ma_shader);
	auto it = pstate->mat_names.find(raw_shader);
	if (it != pstate->mat_names.end()) {
	    curr_mesh->mMaterialIndex = it->second;
	} else {
	    aiMaterial* mat = new aiMaterial();

	    /* for brlcad shaders, a space means we have additional shader params
	     * in the form "shader_name param1=x .."
	     */
	    size_t space = raw_shader.find(" ");
	    std::string mat_args;
	    if (space != std::string::npos)
		mat_args = raw_shader.substr(space + 1);

	    /* 'plastic' defaults */
	    std::map<std::string, float> def_args = {
		{"tr", 0.0f},
		{"re", 0.0f},
		{"sp", 0.7f},
		{"di", 0.3f},
		{"ri", 1.0f},
		{"ex", 0.0f},
		{"sh", 10.0f},
		{"em", 0.0f}
	    };

	    /* parse pairs, updating values in def_args map */
	    std::istringstream arg_stream(mat_args);
	    std::string curr_arg;
	    while (arg_stream >> curr_arg) {
		size_t eq = curr_arg.find("=");
		if (eq == std::string::npos)
		    continue;

		try {
		    def_args[curr_arg.substr(0, eq)] = std::stof(curr_arg.substr(eq + 1));
		} catch (const std::exception &) {
		    bu_log("WARNING: invalid shader parameter '%s' ignored\n", curr_arg.c_str());
		}
	    }

	    /* assign shader properties
             * NOTE: all these attributes are not guaranteed to survive the export
             * depending on the output format
             */
	    aiString mat_name(raw_shader);
	    mat->AddProperty(&mat_name, AI_MATKEY_NAME);

            /* exporter seems to prefer opacity over transparency matkey */
            float opacity = 1 - def_args["tr"];
	    mat->AddProperty<float>(&opacity, 1, AI_MATKEY_OPACITY);
	    mat->AddProperty<float>(&def_args["re"], 1, AI_MATKEY_REFLECTIVITY);
	    mat->AddProperty<float>(&def_args["sp"], 1, AI_MATKEY_SPECULAR_FACTOR);
	    mat->AddProperty<float>(&def_args["di"], 1, AI_MATKEY_SHININESS_STRENGTH);
	    mat->AddProperty<float>(&def_args["ri"], 1, AI_MATKEY_REFRACTI);
	    mat->AddProperty<float>(&def_args["ex"], 1, AI_MATKEY_ANISOTROPY_FACTOR);
	    mat->AddProperty<float>(&def_args["sh"], 1, AI_MATKEY_SHININESS);
	    mat->AddProperty<float>(&def_args["em"], 1, AI_MATKEY_EMISSIVE_INTENSITY);

	    aiColor4D col(tsp->ts_mater.ma_color[0], tsp->ts_mater.ma_color[1], tsp->ts_mater.ma_color[2], 1.0f);
	    mat->AddProperty(&col, 1, AI_MATKEY_COLOR_DIFFUSE);

	    /* add new material to map. Scene material slot 0 is reserved for the default material. */
	    pstate->mats.push_back(mat);
	    size_t scene_mat_index = pstate->mats.size();
	    curr_mesh->mMaterialIndex = scene_mat_index;
	    pstate->mat_names.emplace(raw_shader, scene_mat_index);
	}
    } else {
	curr_mesh->mMaterialIndex = 0;
    }

    /* generate node */
    aiString name(path_name);
    curr_node->mName = name;
    bu_free(path_name, "db_path_to_string");

    /* set node transformation
     * NOTE: facetize takes into account transformation, so we set identity matrix
     */
    aiMatrix4x4 trans;
    curr_node->mTransformation = trans;

    /* the current node will be a child of the scene root and have no children */
    curr_node->mParent = pstate->scene->mRootNode;
    curr_node->mNumChildren = 0;

    /* point the current node mesh index to newly created mesh */
    curr_node->mMeshes = new unsigned int[1];
    curr_node->mMeshes[0] = pstate->meshes.size();
    curr_node->mNumMeshes = 1;

    /* keep track of new mesh and node */
    pstate->children.push_back(curr_node);
    pstate->meshes.push_back(curr_mesh);
}

static void
assetimport_write_create_opts(const struct bu_arg_schema **schema, void **dest_options_data)
{
    assetimport_write_options_t* options_data;

    BU_ALLOC(options_data, assetimport_write_options_t);
    *dest_options_data = options_data;
    *schema = &assetimport_write_schema;

    options_data->format = NULL;
    options_data->model_workaround = NULL;

}


static void
assetimport_write_free_opts(void *options_data)
{
    bu_free(options_data, "options_data");
}

static int
assetimport_write(struct gcv_context *context, const struct gcv_opts *gcv_options, const void *options_data, const char *dest_path)
{
    assetimport_write_state_t state;
    struct gcv_region_end_data gcvwriter { NULL, NULL, NULL };
    struct db_tree_state tree_state;
    int ret = 1;

    gcvwriter.write_region = nmg_to_assetimport;
    gcvwriter.vlfree = &rt_vlfree;
    gcvwriter.client_data = &state;

    state.gcv_options = gcv_options;
    state.assetimport_write_options = (assetimport_write_options_t*)options_data;

    /* check and validate the specified output file type against ai
     * checks using file extension if no --format is supplied
     * this is likely all a 'can_write' function would need
     */
    const char* outext = strip_at_char((char*)dest_path, '.');
    if (state.assetimport_write_options->format)     /* intentional setting format trumps file extension */
	outext = state.assetimport_write_options->format;
    const aiExportFormatDesc* fmt_desc = NULL;
    bool found_fmt = false;
    if (!outext) {
	bu_log("ERROR: Please provide a file with an extension, or specify format with --format\n");
	return 0;
    }
    Assimp::Exporter exporter;
    for (size_t i = 0, end = exporter.GetExportFormatCount(); i < end; ++i) {
	fmt_desc = exporter.GetExportFormatDescription(i);
	if (!bu_strcmp(outext, fmt_desc->fileExtension)) {
	    found_fmt = true;
	    break;
	}
    }
    if (!found_fmt) {
	bu_log("ERROR: Non-supported file format (%s)\n", outext);
	return 0;
    }

    std::string output_path = dest_path ? dest_path : "";
    if (BU_STR_EQUAL(fmt_desc->id, "pbrt")) {
	/* The SDK rebuilds the filename with a lowercase .pbrt suffix. */
	const std::string extension = ".pbrt";
	if (output_path.size() < extension.size() ||
	    output_path.compare(output_path.size() - extension.size(), extension.size(), extension)) {
	    bu_log("The SDK PBRT writer requires a .pbrt destination suffix\n");
	    return 0;
	}
	/* Keep the SDK's parent nonempty for bare names and root paths. */
	const size_t separator = output_path.find_last_of("/\\");
	output_path.insert(separator == std::string::npos ? 0 : separator + 1, "./");
	exporter.SetIOHandler(new pbrt_io_system(output_path));
    }

    /* generate aiScene from .g */
    state.scene = new aiScene();
    state.scene->mRootNode = new aiNode();

    RT_DBTS_INIT(&tree_state);
    tree_state.ts_tol = &state.gcv_options->calculational_tolerance;
    tree_state.ts_ttol = &state.gcv_options->tessellation_tolerance;
    tree_state.ts_m = &state.the_model;

    /* make empty NMG model */
    state.the_model = nmg_mm();
    state.vlfree = &rt_vlfree;

    /* Walk indicated tree(s).  Each region will be output separately */
    if (state.assetimport_write_options->model_workaround) {
	const char* single[1] = { state.assetimport_write_options->model_workaround };
	(void) db_walk_tree(context->dbip, 1, single,
		1,
		&tree_state,
		0,			/* take all regions */
		(gcv_options->tessellation_algorithm == GCV_TESS_MARCHING_CUBES)?gcv_region_end_mc:gcv_region_end,
		(gcv_options->tessellation_algorithm == GCV_TESS_MARCHING_CUBES)?NULL:rt_booltree_leaf_tess,
		(void *)&gcvwriter);
    } else {
	(void) db_walk_tree(context->dbip, gcv_options->num_objects, (const char **)gcv_options->object_names,
		1,
		&tree_state,
		0,			/* take all regions */
		(gcv_options->tessellation_algorithm == GCV_TESS_MARCHING_CUBES)?gcv_region_end_mc:gcv_region_end,
		(gcv_options->tessellation_algorithm == GCV_TESS_MARCHING_CUBES)?NULL:rt_booltree_leaf_tess,
		(void *)&gcvwriter);
    }

    /* update the scene */
    aiNode** conv_children = new aiNode*[state.children.size()];
    for (size_t i = 0; i < state.children.size(); i++) {
	conv_children[i] = state.children[i];
    }
    state.scene->mRootNode->addChildren(state.children.size(), conv_children);

    state.scene->mMeshes = new aiMesh*[state.meshes.size()];
    for (size_t i = 0; i < state.meshes.size(); i++)
	state.scene->mMeshes[i] = state.meshes[i];
    state.scene->mNumMeshes = state.meshes.size();

    /* index 0 assigns 'plastic' to any region without a shader set */
    state.scene->mNumMaterials = state.mats.size() + 1;
    state.scene->mMaterials = new aiMaterial*[state.scene->mNumMaterials]();

    aiMaterial *def = new aiMaterial();
    aiString def_name("plastic");
    def->AddProperty(&def_name, AI_MATKEY_NAME);
    state.scene->mMaterials[0] = def;

    for (size_t i = 0; i < state.mats.size(); i++)
	state.scene->mMaterials[i+1] = state.mats[i];

    /* The PBRT exporter expects a collection even without scene metadata. */
    if (BU_STR_EQUAL(fmt_desc->id, "pbrt"))
	state.scene->mMetaData = new aiMetadata();

    if (!validate_assimp_scene(state.scene)) {
	ret = 0;
    } else {
	/* export. The fourth argument is an Assimp postprocess flag mask, not scene->mFlags. */
	aiReturn airet = exporter.Export(state.scene, fmt_desc->id, output_path, 0);
	if (airet != AI_SUCCESS) {
	    bu_log("ERROR: %s\n", exporter.GetErrorString());
	    ret = 0;
	}
    }

    /* Release dynamic storage */
    nmg_km(state.the_model);
    rt_vlist_cleanup();

    return ret;
}

/* filter setup */
extern "C"
{
    extern const struct gcv_filter gcv_conv_assetimport_write = {
	"Assetimport Writer", GCV_FILTER_WRITE, BU_MIME_MODEL_VND_ASSETIMPORT, NULL,
	assetimport_write_create_opts, assetimport_write_free_opts, assetimport_write
    };
}


/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
