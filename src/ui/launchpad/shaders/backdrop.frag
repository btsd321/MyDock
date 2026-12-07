#version 440

layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 fragColor;

layout(binding = 0) uniform sampler2D backdropTexture;

void main()
{
    fragColor = texture(backdropTexture, vec2(uv.x, 1.0 - uv.y));
}
