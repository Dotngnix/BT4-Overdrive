#version 450
// WiiU-PORT-LAB: the GX2 back end's present (gx2_rt.c): a target's picture drawn over the scan buffer, and a
// picture of GS memory drawn over a target. With fx.vert: vUv is 0..1 over the destination, top row first.
layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 outColor;
layout(set = 2, binding = 0) uniform sampler2D src;
layout(set = 3, binding = 0) uniform Params {
    vec4 uvScale; // xy: the part of the source shown (the GS picture is the top-left 512 x 448 of a 1024 target)
} p;
void main() {
    outColor = vec4(texture(src, vUv * p.uvScale.xy).rgb, 1.0);
}
