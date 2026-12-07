#version 440

layout(location = 0) in vec2 position;
layout(location = 0) out vec2 uv;

void main()
{
    // 全屏三角形/四边形：position 已是裁剪空间坐标，uv 由位置换算
    uv = position * 0.5 + 0.5;
    gl_Position = vec4(position, 0.0, 1.0);
}
