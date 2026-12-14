#version 440
// Fullscreen quad in widget device pixels (y down).
layout(location = 0) in vec2 position;
layout(location = 0) out vec2 vertex;

layout(std140, binding = 0) uniform Buf {
    mat4 mvp;
    vec4 texSizeDpr;   // xy = backdrop size (device px), z = dpr, w = box count
    vec4 winRect;      // window rect in layer device px (x, y, w, h)
    vec4 params0;      // x = window radius, y = squircle, z = bezel, w = refraction
    vec4 params1;      // x = aberration, y = blur, z = saturation, w = highlight
    vec4 tint;         // premultiplied-free rgb + strength
    vec4 windowBg;     // backdrop colour (premultiplied), what the strip fades into
    vec4 edge;         // x = edge fade strength, y = edge blur, z = strip height, w = dark
    vec4 boxes[8];     // xy = centre, zw = half size
    vec4 boxParams[8]; // x = corner radius, y = hover/pressed lift
} ubuf;

void main()
{
    vertex = position;
    gl_Position = ubuf.mvp * vec4(position, 0.0, 1.0);
}
