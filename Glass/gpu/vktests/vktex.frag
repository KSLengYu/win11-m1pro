/*
 * vktex.frag -- vkcube --scene texquad|texlinear: one combined image sampler
 * at set 0 binding 0, read with texture(). The sampler is IMMUTABLE in a
 * push-descriptor set layout and the image is pushed with
 * vkCmdPushDescriptorSetKHR -- the descriptor shape vkd3d-proton's fallback
 * present uses. Unlike the cube, this needs a sampler at draw time.
 *
 * Regenerate with:
 *   glslangValidator -V --vn vktex_frag_spv -o vktex_frag.h vktex.frag
 */
#version 450

layout(set = 0, binding = 0) uniform sampler2D tex;

layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 color;

void main()
{
    color = texture(tex, uv);
}
