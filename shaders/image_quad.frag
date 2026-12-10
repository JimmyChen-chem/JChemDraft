#version 450
// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

layout(set = 1, binding = 0) uniform sampler2D u_imageTex;

layout(location = 0) in vec2 v_uv;
layout(location = 1) flat in float v_opacity;

layout(location = 0) out vec4 fragColor;

void main() {
    // Premultiplied RGBA8 texture: multiply all 4 channels by annotation opacity.
    vec4 tex = texture(u_imageTex, v_uv) * clamp(v_opacity, 0.0, 1.0);
    if (tex.a <= 0.0001) discard;
    fragColor = tex;
}
