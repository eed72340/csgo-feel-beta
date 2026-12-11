#pragma once

// probe_scan.h —— 「先找对象、再找槽」的两级发现器（namespace feel::probe）。
//
// 为什么需要它：
//   bone::ProbeSlots 只能对**已经拿到对象指针**的 vtable 装探针；而 viewmodel 骨骼数组
//   从 pawn 出发要经过 2~3 层指针（pawn -> weaponServices -> viewmodel -> sceneNode -> bones）。
//   写死 RVA 在这个仓库里已经被证明会随更新失效，所以这里用「结构自证明」的搜法：
//     1. 8 字节值落在堆区间（LooksLikePointer）
//     2. 它指的对象的 vtable 落在 client.dll 里（VtableInModule）
//     3. 它（或它某个字段）能通过 bone::Detect 的四元数/基向量自证
//   只有三层全过才算命中；任何一层不过就丢弃，绝不猜。
//
// 槽标定：
//   ProbeSlots 给出每个槽的调用次数，PickPerFrameSlot 选出「每帧恰好一次」的那个，
//   SaveSlot / LoadSlot 把它记进 csgo_feel.slots.ini，下次启动直接复用。

#include <windows.h>
#include <cstdint>
#include <string>
#include <vector>

#include "anim_hook.h"
#include "hook_engine.h"
#include "mem.h"

namespace feel::probe
{
struct Object
{
    uintptr_t address = 0;
    uintptr_t vtable = 0;
    int depth = 0; // 1 = root 的字段指向它，2 = 再深一层
};

bool LooksLikePointer(uintptr_t value);
bool VtableInModule(uintptr_t vtable, const ModuleInfo& module);

// 扫 [base, base+bytes) 里所有「指向 client.dll 对象」的字段值。
void FindObjects(uintptr_t base, size_t bytes, const ModuleInfo& module, std::vector<Object>& out,
                 size_t maxOut = 32);

struct SkeletonHit
{
    uintptr_t owner = 0;      // 拥有骨骼数组的对象
    uintptr_t field = 0;      // 骨骼数组指针所在的地址
    int fieldOffset = -1;     // 相对 owner
    int depth = 0;
    bone::Skeleton skeleton;
};

// 从一组根对象（通常是 pawn）出发找骨骼数组。只返回通过 bone::Detect 自证的命中。
void SearchSkeleton(const std::vector<uintptr_t>& roots, const ModuleInfo& module,
                    std::vector<SkeletonHit>& out, size_t maxOut = 8);

// 选出「每帧一次」的槽；frames 用于判断次数是否落在 [0.8, 1.2] 倍。没有就返回 -1。
int PickPerFrameSlot(const std::vector<bone::SlotProbe>& probes, int frames);

// csgo_feel.slots.ini：一行 anim_slot=N
bool SaveSlot(const std::wstring& directory, int slot);
int LoadSlot(const std::wstring& directory);

} // namespace feel::probe
