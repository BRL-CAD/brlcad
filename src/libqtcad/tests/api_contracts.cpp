/*              A P I _ C O N T R A C T S . C P P
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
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
/** @file api_contracts.cpp
 *
 * Regression coverage for public libqtcad API contracts.
 */

#include "common.h"

#include <array>
#include <vector>

#include <QCoreApplication>
#include <QMouseEvent>

#include "bu/app.h"
#include "qtcad/QgAccordion.h"
#include "qtcad/QgAppExecDialog.h"
#include "qtcad/QgAttributesModel.h"
#include "qtcad/QgColorRGB.h"
#include "qtcad/QgConsole.h"
#include "qtcad/QgConsoleListener.h"
#include "qtcad/QgDockWidget.h"
#include "qtcad/QgFlowLayout.h"
#if defined(QTCAD_API_CONTRACTS_OPENGL)
#include "qtcad/QgGL.h"
#endif
#include "qtcad/QgGeomImport.h"
#include "qtcad/QgKeyVal.h"
#include "qtcad/QgMeasureFilter.h"
#include "qtcad/QgModel.h"
#include "qtcad/QgPolyFilter.h"
#include "qtcad/QgQuadView.h"
#include "qtcad/QgSelectFilter.h"
#include "qtcad/QgSignalFlags.h"
#include "qtcad/QgSketchFilter.h"
#include "qtcad/QgSW.h"
#include "qtcad/QgToolPalette.h"
#include "qtcad/QgTreeSelectionModel.h"
#include "qtcad/QgTreeView.h"
#include "qtcad/QgUtil.h"
#include "qtcad/QgView.h"
#include "qtcad/QgViewCtrl.h"
#include "qtcad/defines.h"


class TestMeasureFilter : public QgMeasureFilter
{
    public:
	std::vector<std::array<fastf_t, 3> > points;
	size_t next_point = 0;

	bool get_point() override
	{
	    if (next_point >= points.size())
		return false;

	    VMOVE(mpnt, points[next_point].data());
	    next_point++;
	    return true;
	}
};


static bool
send_mouse_event(QgMeasureFilter *filter, QEvent::Type type,
	Qt::MouseButton button, Qt::MouseButtons buttons)
{
    const QPointF position(0.0, 0.0);
    QMouseEvent event(type, position, position, button, buttons,
	Qt::NoModifier);
    return filter->eventFilter(NULL, &event);
}


static int
test_keyval_model_contract(void)
{
    QgKeyValModel model;
    if (model.rootNode() || model.rowCount(QModelIndex()) || model.index(0, 0, QModelIndex()).isValid() ||
	model.parent(QModelIndex()).isValid())
	return 1;

    QgKeyValNode root;
    QgKeyValNode *name_node = new QgKeyValNode(&root);
    name_node->name = "name";
    name_node->value = "old name";
    QgKeyValNode *child_node = new QgKeyValNode(name_node);
    child_node->name = "child";
    child_node->value = "value";

    model.setRootNode(&root);
    QModelIndex name_index = model.index(0, 0, QModelIndex());
    QModelIndex value_index = model.index(0, 1, QModelIndex());
    QModelIndex child_index = model.index(0, 0, name_index);
    if (!name_index.isValid() || !value_index.isValid() || !child_index.isValid() ||
	model.parent(name_index).isValid() || model.parent(child_index) != name_index ||
	model.rowCount(value_index) || model.NodeIndex(&root).isValid() ||
	model.headerData(0, Qt::Vertical, Qt::DisplayRole).isValid())
	return 1;

    if (!model.setData(name_index, QVariant("new name")) ||
	model.data(name_index, Qt::DisplayRole).toString() != "new name" ||
	model.data(name_index, Qt::EditRole).toString() != "new name")
	return 1;

    if (!model.setData(value_index, QVariant("new value")) ||
	model.data(value_index, Qt::DisplayRole).toString() != "new value" ||
	model.data(value_index, Qt::EditRole).toString() != "new value")
	return 1;

    model.setRootNode(NULL);
    return model.rootNode() || model.rowCount(QModelIndex()) || model.index(0, 0, QModelIndex()).isValid();
}


static int
test_measure_angle_units(void)
{
    struct bview view = {};
    bv_init(&view, NULL);
    view.gv_width = 100;
    view.gv_height = 100;

    TestMeasureFilter filter;
    filter.v = &view;
    filter.points = {
	{{0.0, 0.0, 0.0}}, {{1.0, 0.0, 0.0}},
	{{1.0, 0.0, 0.0}}, {{1.0, 1.0, 0.0}}
    };

    bool events_handled =
	send_mouse_event(&filter, QEvent::MouseButtonPress, Qt::LeftButton, Qt::LeftButton) &&
	send_mouse_event(&filter, QEvent::MouseMove, Qt::NoButton, Qt::LeftButton) &&
	send_mouse_event(&filter, QEvent::MouseButtonRelease, Qt::LeftButton, Qt::NoButton) &&
	send_mouse_event(&filter, QEvent::MouseButtonPress, Qt::LeftButton, Qt::LeftButton);
    bool angle_units_are_correct = filter.mode == 3 &&
	NEAR_EQUAL(filter.angle(true), M_PI / 2.0, SMALL_FASTF) &&
	NEAR_EQUAL(filter.angle(false), 90.0, SMALL_FASTF);

    bv_free(&view);
    return !events_handled || !angle_units_are_correct;
}


int
main(int argc, char *argv[])
{
    bu_setprogname(argv[0]);
    QCoreApplication app(argc, argv);

    if (test_keyval_model_contract() || test_measure_angle_units())
	return 1;

    return 0;
}


// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
