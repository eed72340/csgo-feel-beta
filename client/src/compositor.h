#pragma once

namespace feel
{
// 合成层输入：所有分量都已经算好，这里只负责叠加、缩放、夹紧。
// 把公式从 bob_apply 的工作线程里抽出来，才能离线断言符号和边界。
struct CompositeInputs
{
    float baseX = 0.0f;        // 进入插件前的原始 viewmodel_offset_x
    float baseZ = 0.0f;        // 原始 viewmodel_offset_z
    float bobLat = 0.0f;       // 左右晃动
    float bobShift = 0.0f;     // 横移滞后
    float bobVert = 0.0f;      // 上下晃动
    float bobLower = 0.0f;     // 跑动下沉
    float deployOffset = 0.0f; // 切枪（<=0，向下）
    float recoilOffset = 0.0f; // 上扬（>=0，向上）
    float xScale = 0.02f;
    float yScale = 0.02f;
};

struct CompositeOffsets
{
    float x = 0.0f;
    float z = 0.0f;
};

// x = base_x + (bobLat + bobShift) * xScale
// z = base_z + (bobVert - bobLower) * yScale + deploy + recoil
// 两个轴都夹在 CS2 viewmodel_offset 的安全范围内。
CompositeOffsets Compose(const CompositeInputs& in);
} // namespace feel
