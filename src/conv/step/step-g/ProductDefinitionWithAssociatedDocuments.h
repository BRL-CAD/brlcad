/*                 ProductDefinitionWithAssociatedDocuments.h
 * BRL-CAD
 *
 * Copyright (c) 1994-2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this file; see the file named COPYING for more
 * information.
 */
/** @file step/ProductDefinitionWithAssociatedDocuments.h
 *
 * Adapter for a product definition that carries document references.  The
 * shared configuration graph retains those references; this class supplies
 * the inherited ProductDefinition behavior needed by factory clients.
 *
 */

#ifndef CONV_STEP_STEP_G_PRODUCTDEFINITIONWITHASSOCIATEDDOCUMENTS_H
#define CONV_STEP_STEP_G_PRODUCTDEFINITIONWITHASSOCIATEDDOCUMENTS_H

#include "STEPEntity.h"

#include "sdai.h"

#include "ProductDefinition.h"

class ProductDefinitionWithAssociatedDocuments: public ProductDefinition
{
private:
    static string entityname;
    static EntityInstanceFunc GetInstance;

public:
    ProductDefinitionWithAssociatedDocuments();
    virtual ~ProductDefinitionWithAssociatedDocuments();
    ProductDefinitionWithAssociatedDocuments(STEPWrapper *sw, int step_id);
    bool Load(STEPWrapper *sw, SDAI_Application_instance *sse) override;
    string ClassName();
    void Print(int level) override;

    //static methods
    static STEPEntity *Create(STEPWrapper *sw, SDAI_Application_instance *sse);
};

#endif /* CONV_STEP_STEP_G_PRODUCTDEFINITIONWITHASSOCIATEDDOCUMENTS_H */

/*
 * Local Variables:
 * tab-width: 8
 * mode: C++
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
