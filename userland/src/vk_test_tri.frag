// vk_test's triangle (vk_test.c, step 4): the interpolated colour, opaque.
// glslangValidator -V --target-env vulkan1.1 --vn vk_test_tri_frag_spv -o vk_test_tri_frag.h vk_test_tri.frag
#version 450
layout(location = 0) in vec3 v_color;
layout(location = 0) out vec4 o;

void main()
{
	o = vec4(v_color, 1.0);
}
