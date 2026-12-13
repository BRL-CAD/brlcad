/*                      B I N D I N G S . H
 * BRL-CAD
 *
 * Copyright (c) 2021-2026 United States Government as represented by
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
/** @file bindings.h
 *
 * CAD specific logic for use in Qt event binding overrides.
 *
 */

#include <QKeyEvent>
#include <QMouseEvent>
#include <QWheelEvent>

#include "bv/defines.h"

int CADkeyPressEvent(struct bview *v, int x_prev, int y_prev, QKeyEvent *k);

int CADkeyReleaseEvent(struct bview *v, QKeyEvent *event);

int CADmousePressEvent(struct bview *v, int x_prev, int y_prev, QMouseEvent *e);

bool CADmouseIsClick(double x_press, double y_press, const QMouseEvent *e);

int CADmouseReleaseEvent(struct bview *v, bool is_click, QMouseEvent *e, int mode);

int CADmouseMoveEvent(struct bview *v, int x_prev, int y_prev, QMouseEvent *e, int mode);

int CADwheelEvent(struct bview *v, QWheelEvent *e);

