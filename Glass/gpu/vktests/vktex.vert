/*
 * vktex.vert -- the fullscreen triangle for vkcube --scene texquad|texlinear,
 * shaped like vkd3d-proton's fallback present: three vertices from
 * gl_VertexIndex, no vertex buffer, vkCmdDraw(3).
 *
 * The visible [0,1]^2 of `coord` covers the target with (0,0) at the top-left
 * pixel (Vulkan's framebuffer origin). uv = coord * scale + offset (push
 * constant), so pixel (x, y) of a WxH target samples
 *   uv = ((x + 0.5) / W, (y + 0.5) / H) * scale + offset.
 * texquad uses scale 1, offset 0; texlinear uses a non-integer tile factor
 * and an offset so uv runs outside 0..1.
 *
 * Regenerate with:
 *   glslangValidator -V --vn vktex_vert_spv -o vktex_vert.h vktex.vert
 */
#version 450

layout(push_constant) uniform PC { vec2 scale; vec2 offset; } pc;

layout(location = 0) out vec2 uv;

void main()
{
    vec2 coord = vec2(float((gl_VertexIndex << 1) & 2), float(gl_VertexIndex & 2));
    uv = coord * pc.scale + pc.offset;
    gl_Position = vec4(coord * 2.0 - 1.0, 0.0, 1.0);
}
