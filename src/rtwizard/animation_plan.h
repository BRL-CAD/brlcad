/*              A N I M A T I O N _ P L A N . H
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

#ifndef RTWIZARD_ANIMATION_PLAN_H
#define RTWIZARD_ANIMATION_PLAN_H

#include <string>
#include <vector>

enum class DatabaseOperationType {
    Transform,
    Material,
    Color,
    Temperature
};

struct DatabaseOperation {
    DatabaseOperationType type;
    std::string path;
    std::string action;
    std::vector<double> values;
    std::string text;
};

struct AnimationFrame {
    double time = 0.0;
    double viewsize = 0.0;
    std::vector<double> orientation;
    std::vector<double> eye;
    double perspective = 0.0;
    std::string cut_plane;
    std::vector<DatabaseOperation> operations;
};

struct AnimationPlan {
    double duration = 0.0;
    int fps = 0;
    bool cyclic = false;
    int plays = 0;
    std::vector<AnimationFrame> frames;
};

void normalize_animation_vector(std::vector<double> &vector, const std::string &where);
int animation_frame_count(double duration, int fps, int requested, bool cyclic);
std::vector<double> animation_look_at_quaternion(const std::vector<double> &direction,
    const std::vector<double> &up);
AnimationFrame make_animation_frame(double time, double viewsize,
    const std::vector<double> &orientation, const std::vector<double> &eye,
    double perspective);

#endif /* RTWIZARD_ANIMATION_PLAN_H */
