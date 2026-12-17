// vk_test's triangle (vk_test.c, step 4): a position and a colour from the vertex buffer, the colour interpolated.
// glslangValidator -V --target-env vulkan1.1 --vn vk_test_tri_vert_spv -o vk_test_tri_vert.h vk_test_tri.vert
#version 450
layout(location = 0) in vec2 pos;
layout(location = 1) in vec3 color;
layout(location = 0) out vec3 v_color;

void main()
{
	gl_Position = vec4(pos, 0.0, 1.0);
	v_color = color;
}
