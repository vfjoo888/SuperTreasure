#version 450
// Stereo 3D composite (nvn_stereo.cpp): one eye's picture into its part of the output (the viewport), fit into `box`,
// with the overlay (premultiplied: drawn by Dear ImGui over transparent black) on top, moved by `ui.y` for its depth.
// ui.z = 1: the overlay alone, flat over the whole output (the F1 menu while it is open). Blending is premultiplied
// (ONE, ONE_MINUS_SRC_ALPHA): the eye pass writes alpha 1 and replaces what is there.
layout(set = 0, binding = 0) uniform sampler2D eye;
layout(set = 0, binding = 1) uniform sampler2D ui;
layout(push_constant) uniform P {
    vec4 box;   // where the picture sits in the viewport (uv): x0 y0 w h
    vec4 crop;  // the part of the eye texture shown: u0 v0 du dv
    vec4 ui;    // x: overlay on, y: overlay shift (uv), z: overlay alone, w: unused
} p;
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 color;
void main() {
    if (p.ui.z > 0.5) {
        color = texture(ui, uv);
        return;
    }
    vec2 b = (uv - p.box.xy) / p.box.zw;
    vec3 c = vec3(0.0);
    if (all(greaterThanEqual(b, vec2(0.0))) && all(lessThanEqual(b, vec2(1.0))))
        c = texture(eye, p.crop.xy + b * p.crop.zw).rgb;
    if (p.ui.x > 0.5) {
        vec2 u = vec2(uv.x + p.ui.y, uv.y);
        if (u.x >= 0.0 && u.x <= 1.0) {
            vec4 o = texture(ui, u);
            c = o.rgb + c * (1.0 - o.a);
        }
    }
    color = vec4(c, 1.0);
}
