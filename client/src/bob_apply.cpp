#define NOMINMAX
#include "bob_apply.h"
#include "anim.h"
#include "aimpunch.h"
#include "anim_hook.h"
#include "bob.h"
#include "camera_hook.h"
#include "createmove_hook.h"
#include "engine_bob.h"
#include "hook_engine.h"
#include "hook_targets.h"
#include "prediction_hook.h"
#include "recoil_hook.h"
#include "eye_offset.h"
#include "probe_scan.h"
#include "usercmd_probe.h"
#include "view_bob.h"
#include "view_offset.h"
#include "compositor.h"
#include "cvar.h"
#include "frame_hook.h"
#include "game_state.h"
#include "state.h"
#include "telemetry.h"
#include "log.h"
#include "mem.h"
#include "weapon_catalog.h"
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
namespace feel {
namespace {
struct Runtime {
 HANDLE thread=nullptr, stop=nullptr, instance=nullptr;
 FloatCvar x,y,z;
 float bx=0,by=0,bz=0;
 bool applied=false;
 BobApplySettings settings;
 WeaponCatalog catalog;
 // ini 里的逐类覆盖先记在这里，读完文件再统一落到 catalog，避免键顺序影响结果。
 float switchAmount[WeaponCatalog::kClassCount];
 float switchDuration[WeaponCatalog::kClassCount];
 // 渲染帧钩子：工作线程只算值，Present 回调里统一写 offset，
 // 避免 2ms 线程的写入落在引擎同帧动画更新中间。钩子不可用时退回直接写（旧行为）。
 SRWLOCK applyLock=SRWLOCK_INIT;
 float pendingX=0,pendingZ=0;
 bool hookLive=false,hookActive=false;
 // 引擎级 hook：全部默认关闭。没在游戏里确认锚点之前不许装（fail-closed）。
 bool hooksEnabled=false;
 ModuleInfo client{}; // client.dll 基址/映像，cvar 交叉验证要用
 bone::Settings boneSettings{};
 cam::Settings camSettings{};
 recoil::Settings recoilSettings{};
 pred::Settings predSettings{};
 vbob::Settings vbobSettings{};
 punch::Settings punchSettings{};
 cm::Settings cmSettings{};
 bool boneLive=false,camLive=false,recoilLive=false,predLive=false,vbobLive=false,punchLive=false;
 bool cmLive=false;
 // 相机 bob 的真实写入口（pawn 的视线偏移）。offset<0 时只算不写。
 eye::Settings eyeSettings{};
 bool eyeLive=false;
 // 视线偏移自动标定（eye_autocal=1）：ini 里已有偏移时直接跳过。
 bool eyeAutoCal=false;
 // 引擎 bob 采样（bob_engine=1）：直接用引擎算出来的 eyeOrigin 增量，不再自算相位。
 ebob::Settings ebobSettings{};
 ebob::Sample ebobSample{};
 bool ebobLive=false;
 eye::CalibSettings eyeCalSettings{};
 eye::Calibrator eyeCal{};
 std::vector<eye::Triple> eyeCalCandidates{};
 // 骨骼对象的自动发现：anim_slot=auto 时启动后自己找对象、装探针、挑每帧一次的槽、
 // 把结果写进 csgo_feel.slots.ini，下次直接复用。
 bool boneAutoSlot=false;
 bool boneSlotExplicit=false; // ini 里真的写了 anim_slot（-1 也算显式）
 bool boneSlotResolved=false;
 uint64_t boneProbeAtMs=0;
 int boneProbeAttempts=0;
 // 共享内存控制通道 / 测量回传是否可用。
 bool stateLive=false;
 // CUserCmd 字段偏移的数值自证结果（拿到 cmd 指针后才会被填）。
 ucmd::Layout ucmdLayout{};
 bool ucmdProbe=false;
 // 模块目录：各种标定结果都写在这里，避免再算一遍 GetModuleFileNameW。
 std::wstring moduleDir;
} rt;

int SwitchClassIndex(const char* name) {
 struct Entry { const char* name; int index; };
 static const Entry entries[] = {
  {"rifle",static_cast<int>(WeaponClass::Rifle)},
  {"smg",static_cast<int>(WeaponClass::Smg)},
  {"pistol",static_cast<int>(WeaponClass::Pistol)},
  {"sniper",static_cast<int>(WeaponClass::Sniper)},
  {"shotgun",static_cast<int>(WeaponClass::Shotgun)},
  {"lmg",static_cast<int>(WeaponClass::Lmg)},
  {"knife",static_cast<int>(WeaponClass::Knife)},
  {"grenade",static_cast<int>(WeaponClass::Grenade)},
  {"c4",static_cast<int>(WeaponClass::C4)}
 };
 for(const auto& e:entries) if(!strcmp(name,e.name)) return e.index;
 return -1;
}
bool Focused() {
 // 一次 GetForegroundWindow + 一次 GetWindowThreadProcessId 就够了。
 HWND hwnd=GetForegroundWindow();
 if(!hwnd) return false;
 DWORD pid=0;
 GetWindowThreadProcessId(hwnd,&pid);
 return pid==GetCurrentProcessId();
}
// Present 回调（渲染线程）：只把工作线程算好的最新值写进 offset。
// 不在这里做任何取数 / 积分，避免和渲染线程抢缓存行。
void ApplyFrame() {
 AcquireSRWLockShared(&rt.applyLock);
 if(rt.hookLive) {
  if(rt.x.valid()) *rt.x.value=rt.pendingX;
  if(rt.z.valid()) *rt.z.value=rt.pendingZ;
 }
 ReleaseSRWLockShared(&rt.applyLock);
}
void ApplyOffsets(const CompositeOffsets& out) {
 if(rt.hookActive) {
  // 工作线程只发布待写值，真正写 viewmodel_offset 的是渲染线程。
  AcquireSRWLockExclusive(&rt.applyLock);
  rt.pendingX=out.x; rt.pendingZ=out.z; rt.hookLive=true; rt.applied=true;
  ReleaseSRWLockExclusive(&rt.applyLock);
 } else {
  *rt.x.value=out.x; *rt.y.value=rt.by; *rt.z.value=out.z; rt.applied=true;
 }
}
void Restore() {
 // 先停掉 Present 写入，再恢复基准值，避免渲染线程在恢复后把旧值写回去。
 AcquireSRWLockExclusive(&rt.applyLock);
 rt.hookLive=false;
 if (rt.applied) {
  if(rt.x.valid()) *rt.x.value=rt.bx;
  if(rt.y.valid()) *rt.y.value=rt.by;
  if(rt.z.valid()) *rt.z.value=rt.bz;
  rt.applied=false;
 }
 ReleaseSRWLockExclusive(&rt.applyLock);
}
void LoadSettings() {
 wchar_t path[MAX_PATH]{}; HMODULE self=nullptr;
 GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
  reinterpret_cast<LPCWSTR>(&LoadSettings), &self);
 if(!GetModuleFileNameW(self,path,MAX_PATH)) return;
 std::wstring full(path);
 const size_t cut=full.find_last_of(L"\\/");
 rt.moduleDir=cut==std::wstring::npos?std::wstring():full.substr(0,cut+1);
 full=full.substr(0,cut)+L"\\csgo_feel.ini";
 FILE* file=nullptr;
 if(_wfopen_s(&file,full.c_str(),L"rb")||!file) return;
 char line[512],key[80]; float value;
 float defaultAmount=-1.0f, defaultDuration=-1.0f;
 // qieqiang_amount/time 是旧键：只改 Unknown 类的回退值，不再抹掉逐武器实测时长。
 bool legacyAmountSet=false, legacyDurationSet=false;
 bool sawDeprecatedInput=false;
 int unknownKeys=0;
 for(int i=0;i<WeaponCatalog::kClassCount;++i) { rt.switchAmount[i]=-1.0f; rt.switchDuration[i]=-1.0f; }

 while(fgets(line,sizeof(line),file)) {
  if(sscanf_s(line," %79[^= ] = %f",key,static_cast<unsigned>(sizeof(key)),&value)!=2||!std::isfinite(value)) continue;
  auto& s=rt.settings;
  if(!strcmp(key,"enabled")) s.enabled=value!=0;
  else if(!strcmp(key,"bob")) s.bob=value!=0;
  else if(!strcmp(key,"xscale")) s.xScale=std::clamp(value,0.0f,0.1f);
  else if(!strcmp(key,"yscale")) s.yScale=std::clamp(value,0.0f,0.1f);
  else if(!strcmp(key,"diagnostics")) s.diagnostics=value!=0;
  else if(!strcmp(key,"render_hook")) s.renderHook=value!=0;
  else if(!strcmp(key,"qieqiang")) s.qieqiang=value!=0;
  else if(!strcmp(key,"qieqiang_amount")) { s.qieqiangAmount=std::clamp(value,0.0f,2.5f); legacyAmountSet=true; }
  else if(!strcmp(key,"qieqiang_time")) { s.qieqiangTime=std::clamp(value,0.10f,2.0f); legacyDurationSet=true; }
  else if(!strcmp(key,"recoil")) s.recoil=value!=0;
  else if(!strcmp(key,"recoil_kick")) s.recoilKick=std::clamp(value,0.0f,1.5f);
  else if(!strcmp(key,"recoil_punch_gain")) s.punchGain=std::clamp(value,-3.0f,3.0f);
  else if(!strcmp(key,"allow_unverified_build")) s.allowUnverifiedBuild=value!=0;
  // ---- 引擎级 hook（默认全 0：确认锚点后才打开）----
  else if(!strcmp(key,"hooks")) rt.hooksEnabled=value!=0;
  else if(!strcmp(key,"anim_hook")) rt.boneSettings.enabled=value!=0;
  else if(!strcmp(key,"anim_slot")) { rt.boneSettings.slot=static_cast<int>(value); rt.boneSlotExplicit=true; }
  else if(!strcmp(key,"anim_write")) rt.boneSettings.writeEnabled=value!=0;
  else if(!strcmp(key,"anim_debug")) rt.boneSettings.debug=value!=0;
  else if(!strcmp(key,"anim_slot_frames")) rt.boneSettings.slotProbeFrames=std::clamp(static_cast<int>(value),5,300);
  else if(!strcmp(key,"anim_deg")) rt.boneSettings.amountDeg=std::clamp(value,0.0f,120.0f);
  else if(!strcmp(key,"anim_drop")) rt.boneSettings.dropUnits=std::clamp(value,0.0f,40.0f);
 else if(!strcmp(key,"anim_bend")) rt.boneSettings.bendStrength=std::clamp(value,0.0f,1.0f);
  else if(!strcmp(key,"camera_hook")) rt.camSettings.enabled=value!=0;
  else if(!strcmp(key,"camera_stiffness")) rt.camSettings.stiffness=std::clamp(value,10.0f,900.0f);
  else if(!strcmp(key,"camera_land")) rt.camSettings.landGain=std::clamp(value,0.0f,3.0f);
  else if(!strcmp(key,"camera_roll")) rt.camSettings.strafeRollDeg=std::clamp(value,0.0f,6.0f);
  else if(!strcmp(key,"recoil_hook")) rt.recoilSettings.enabled=value!=0;
  else if(!strcmp(key,"recoil_compensation")) rt.recoilSettings.compensation=std::clamp(value,0.0f,1.5f);
  else if(!strcmp(key,"recoil_decay")) rt.recoilSettings.punchDecay=std::clamp(value,0.5f,40.0f);
  else if(!strcmp(key,"recoil_pitch")) rt.recoilSettings.perShotPitch=std::clamp(value,0.0f,6.0f);
  else if(!strcmp(key,"prediction_hook")) rt.predSettings.enabled=value!=0;
  else if(!strcmp(key,"prediction_assist")) rt.predSettings.airAssist=value!=0;
  else if(!strcmp(key,"prediction_counter")) rt.predSettings.counterAssist=value!=0;
  else if(!strcmp(key,"createmove_hook")) rt.cmSettings.enabled=value!=0;
  else if(!strcmp(key,"createmove_apply")) rt.cmSettings.applyView=value!=0;
  else if(!strcmp(key,"createmove_move")) rt.cmSettings.applyMove=value!=0;
  else if(!strcmp(key,"createmove_log")) rt.cmSettings.logEvery=value!=0;
 else if(!strcmp(key,"bob_camera")) rt.vbobSettings.enabled=value!=0;
 else if(!strcmp(key,"bob_viewmodel")) rt.vbobSettings.viewmodel=value!=0;
 else if(!strcmp(key,"cl_bob")) rt.vbobSettings.params.cl_bob=std::clamp(value,0.0f,0.02f);
 else if(!strcmp(key,"cl_bobcycle")) rt.vbobSettings.params.cl_bobcycle=std::clamp(value,0.1f,4.0f);
 else if(!strcmp(key,"cl_bobup")) rt.vbobSettings.params.cl_bobup=std::clamp(value,0.05f,0.95f);
 else if(!strcmp(key,"cl_bobamt_lat")) rt.vbobSettings.params.cl_bobamt_lat=std::clamp(value,0.0f,1.0f);
 else if(!strcmp(key,"cl_bobamt_vert")) rt.vbobSettings.params.cl_bobamt_vert=std::clamp(value,0.0f,1.0f);
 else if(!strcmp(key,"cl_bob_lower_amt")) rt.vbobSettings.params.cl_bob_lower_amt=std::clamp(value,0.0f,60.0f);
 else if(!strcmp(key,"aimpunch")) rt.punchSettings.enabled=value!=0;
 else if(!strcmp(key,"aimpunch_telemetry")) rt.punchSettings.useTelemetry=value!=0;
 else if(!strcmp(key,"aimpunch_tracking")) rt.punchSettings.tracking=std::clamp(value,0.0f,1.5f);
 else if(!strcmp(key,"aimpunch_decay")) rt.punchSettings.decay=std::clamp(value,0.5f,40.0f);
 else if(!strcmp(key,"aimpunch_offset")) rt.punchSettings.pawnPunchOffset=value>0.0f?static_cast<uint32_t>(value):0u;
 // ---- 相机 bob 的真实写入口（写 pawn 的视线偏移）----
 else if(!strcmp(key,"eye_hook")) rt.eyeSettings.enabled=value!=0;
 else if(!strcmp(key,"viewoffset_offset")) rt.eyeSettings.offset=value>=0.0f?static_cast<int>(value):-1;
 else if(!strcmp(key,"eye_gain")) rt.eyeSettings.gain=std::clamp(value,0.0f,3.0f);
 else if(!strcmp(key,"eye_autocal")) rt.eyeAutoCal=value!=0;
 else if(!strcmp(key,"bob_engine")) rt.ebobSettings.enabled=value!=0;
 else if(!strcmp(key,"bob_engine_still_amp")) rt.ebobSettings.stillAmplitude=std::clamp(value,0.0f,5.0f);
 else if(!strcmp(key,"bob_engine_move_amp")) rt.ebobSettings.moveAmplitude=std::clamp(value,0.0f,5.0f);
 else if(!strcmp(key,"eye_max")) rt.eyeSettings.maxDelta=std::clamp(value,0.0f,20.0f);
 // ---- usercmd 标定（读 csgo_feel.usercmd.ini，见 HOOKS.md §12）----
 else if(!strcmp(key,"usercmd_probe")) rt.ucmdProbe=value!=0;
  // 旧架构的窗口消息触发已移除；这两个键现在只保留兼容解析，不再生效。
  else if(!strcmp(key,"input_trigger")||!strcmp(key,"wheel")) sawDeprecatedInput=true;
  else if(!strcmp(key,"switch_amount_default")) defaultAmount=std::clamp(value,0.0f,2.5f);
  else if(!strcmp(key,"switch_duration_default")) defaultDuration=std::clamp(value,0.10f,2.0f);
  else {
   // switch_amount_<class> / switch_duration_<class>
   const char* rest=nullptr; bool isAmount=false;
   if(!strncmp(key,"switch_amount_",14)) { rest=key+14; isAmount=true; }
   else if(!strncmp(key,"switch_duration_",16)) { rest=key+16; }
   if(rest) {
    int index=SwitchClassIndex(rest);
    if(index>=0) {
     if(isAmount) rt.switchAmount[index]=std::clamp(value,0.0f,2.5f);
     else rt.switchDuration[index]=std::clamp(value,0.10f,2.0f);
    } else {
     ++unknownKeys;
     if(unknownKeys<=20) Log("ini: 未知的武器类别 %s（键 %s 已忽略）",rest,key);
    }
   } else {
    // 任何没被上面分支接住的 key=value 都在这里显式告警，
    // 避免「改了 ini 但完全不生效」的静默失败。
    ++unknownKeys;
    if(unknownKeys<=20) Log("ini: 未知键 %s（已忽略）",key);
   }
  }
 }
 fclose(file);

 if(sawDeprecatedInput)
  Log("ini: input_trigger / wheel 属于旧窗口消息触发，已忽略（本地触发改成 weapon handle 变化）");

 // anim_slot 允许写字面值 auto：那是个字符串，数值解析器读不到，单独再扫一遍原文。
 // 写 auto 的语义是「不要用我给的槽号，启动后自己探针标定 / 复用上次结果」。
 if(_wfopen_s(&file,full.c_str(),L"rb")==0&&file) {
  char text[512]{};
  while(fgets(text,sizeof(text),file)) {
   char key2[80]{}, val2[80]{};
   if(sscanf_s(text," %79[^= ] = %79s",key2,static_cast<unsigned>(sizeof(key2)),
               val2,static_cast<unsigned>(sizeof(val2)))!=2) continue;
   if(strcmp(key2,"anim_slot")||_stricmp(val2,"auto")) continue;
   rt.boneAutoSlot=true;
   rt.boneSlotExplicit=true;
  }
  fclose(file);
 }

 // qieqiang_amount/time 是旧全局键：只作为 Unknown 类的回退，不设置 defaultExplicit，
 // 所以逐武器 legacy ACT_VM_DRAW 时长和逐类基准仍然有效。
 if(legacyAmountSet||legacyDurationSet) {
  SwitchProfile p=rt.catalog.Default();
  if(legacyAmountSet) p.amount=rt.settings.qieqiangAmount;
  if(legacyDurationSet) p.duration=rt.settings.qieqiangTime;
  rt.catalog.SetFallback(p);
 }
 // switch_*_default 才是真正的显式全局覆盖（优先级高于逐类和逐武器基准）。
 const bool amountSet=defaultAmount>=0.0f;
 const bool durationSet=defaultDuration>=0.0f;
 if(amountSet||durationSet) {
  SwitchProfile p=rt.catalog.Default();
  if(amountSet) p.amount=defaultAmount;
  if(durationSet) p.duration=defaultDuration;
  rt.catalog.SetDefault(p);
 }
 for(int i=0;i<WeaponCatalog::kClassCount;++i) {
  if(rt.switchAmount[i]<0.0f&&rt.switchDuration[i]<0.0f) continue;
  // 从当前生效的基准（内置或全局）出发，只改 ini 指定的那几项。
  SwitchProfile p=rt.catalog.Get(static_cast<uint32_t>(i),0);
  if(rt.switchAmount[i]>=0.0f) p.amount=rt.switchAmount[i];
  if(rt.switchDuration[i]>=0.0f) p.duration=rt.switchDuration[i];
  rt.catalog.SetClass(static_cast<WeaponClass>(i),p);
 }
}

// ---------------------------------------------------------------------------
// 引擎级 hook（骨骼 / 相机 / 后坐 / 预测）的启动。
//
// 这个函数只做三件事：只读取证（把锚点候选写进日志）、按 ini 起各模块、汇总一行状态。
// 任何模块拿不到可用锚点就保持关闭 —— 原有的 viewmodel_offset 路径不受影响，
// 所以「打开 hooks 也不会把游戏弄坏」是有意的设计约束。
// ---------------------------------------------------------------------------
void ReportAnchors() {
 // 偏移必须用当前 build 实际生效的值（schema 解析结果），否则锚点会全盘错位。
 const auto& off = GameStateOffsets();
 const struct Probe { const char* name; uint32_t offset; } probes[] = {
  {"m_angEyeAngles", off.eyeAngles},
  {"m_iClip1", off.clip},
  {"m_bInReload", off.inReload},
  {"m_iItemDefinitionIndex", off.ItemDefIndex()},
 };
 for(const auto& probe:probes) {
  const auto candidates=hook::FindByOffset(probe.offset,4);
  Log("[hooks] %s(0x%X): %u 个候选函数", probe.name, probe.offset,
   static_cast<unsigned>(candidates.size()));
  for(const auto& candidate:candidates) Log("[hooks]   %s", candidate.Describe().c_str());
 }
}

// ---------------------------------------------------------------------------
// 运行时 cvar 读取：这是「CS:GO 参数与 CS2 参数交叉验证」的唯一权威来源。
//
// 为什么不能靠 cfg 文件：CS2 的 game/csgo/cfg 里只有投票/说话之类，没有任何
// sv_accelerate / sv_friction / cl_bob* 的赋值；这些 cvar 的默认值编译在 DLL 里。
// 所以只能在运行时读 ConVar 的真实 m_fValue，再和文档值对比。
// ---------------------------------------------------------------------------
void ReportCvars() {
 static const char* names[] = {
  "cl_bob","cl_bobcycle","cl_bobup","cl_bobamt_lat","cl_bobamt_vert","cl_bob_lower_amt",
  "view_recoil_tracking","sv_accelerate","sv_friction","sv_stopspeed","sv_airaccelerate",
  "sv_air_max_wishspeed","sv_gravity","sv_jump_impulse","sv_maxspeed"
 };
 int found=0;
 for(const char* n:names) {
  FloatCvar cvar;
  if(BindFloatCvar(rt.client,n,0,cvar)&&cvar.valid()) {
   Log("[cvar] %s = %.6f", n, *cvar.value);
   ++found;
  } else {
   Log("[cvar] %s 未找到（client.dll 内没有该 ConVarRef）", n);
  }
 }
 Log("[cvar] %d/%d 个运行时值已确认；与 movement/CROSSCHECK.md 的文档值不同就以这里的为准",
  found, static_cast<int>(sizeof(names)/sizeof(names[0])));
}

// 视线偏移自动标定：走 eye::Calibrator 的平台状态机（连续 N 帧抖动 <= tolerance 才算平台），
// 所以「采样跨 tick」不再是问题 —— 蹲/站插值那几帧永远进不了窗口。
void CalibrateEyeTick(const LocalGameState& game) {
 if(!rt.eyeAutoCal||rt.eyeSettings.offset>=0) return;
 const uintptr_t pawn=GameStatePawn();
 if(!pawn) return;
 if(rt.eyeCalCandidates.empty()) {
  if(!eye::ScanTriples(pawn,0x2000,rt.eyeCalCandidates,48)||rt.eyeCalCandidates.empty()) return;
  rt.eyeCal.Begin(rt.eyeCalSettings);
  Log("[eye] 开始自动标定视线偏移，候选 %zu 个",rt.eyeCalCandidates.size());
 }
 const eye::CalibPhase before=rt.eyeCal.Phase();
 rt.eyeCal.Feed(pawn,rt.eyeCalCandidates,game.grounded,game.vz,game.ducking);
 const eye::CalibStatus& status=rt.eyeCal.Status();
 if(rt.eyeCal.Phase()!=before)
  Log("[eye] 标定阶段 %s -> %s（%s，站 z=%.1f 蹲 z=%.1f 差值=%.1f）",
   eye::CalibPhaseName(before),eye::CalibPhaseName(rt.eyeCal.Phase()),status.reason,
   status.standZ,status.crouchZ,status.drop);
 if(rt.eyeCal.Locked()) {
  rt.eyeSettings.offset=rt.eyeCal.Offset();
  rt.eyeLive=eye::Start(rt.eyeSettings);
  Log("[eye] 视线偏移锁定 offset=0x%X（站 z=%.1f 蹲 z=%.1f），写入启用=%d",
   rt.eyeSettings.offset,status.standZ,status.crouchZ,rt.eyeLive?1:0);
 } else if(rt.eyeCal.Phase()==eye::CalibPhase::Failed) {
  Log("[eye] 标定失败：%s（可在 ini 里手工写 viewoffset_offset）",status.reason);
  rt.eyeAutoCal=false;
 }
}

void EngineHooksStart() {
 if(!rt.hooksEnabled) {
  Log("[hooks] hooks=0：引擎级四模块未启用，仅 viewmodel_offset 路径生效");
  return;
 }
 // 锚点取证要扫整个 .text（每个字段一次），只在诊断模式跑。
 if(rt.settings.diagnostics||rt.boneSettings.debug)
  ReportAnchors();
 else
  Log("[hooks] 跳过锚点取证（diagnostics=0 且 anim_debug=0）");

 // 复用上次标定的槽：
 //   - auto：先复用，失败再探针（避免每次启动都改 vtable）；
 //   - 没写 anim_slot：允许复用；
 //   - 显式写 -1：不复用（用户明确要求「只算不写」）。
 if(rt.boneSettings.slot<0&&(rt.boneAutoSlot||!rt.boneSlotExplicit)) {
  const int saved=probe::LoadSlot(rt.moduleDir);
  if(saved>=0) {
   rt.boneSettings.slot=saved;
   Log("[hooks] 复用上次标定的骨骼槽 anim_slot=%d（删 csgo_feel.slots.ini 可重新探针）",saved);
  }
 }
 rt.boneLive=bone::Start(rt.boneSettings)&&rt.boneSettings.slot>=0;
 rt.eyeLive=eye::Start(rt.eyeSettings);
 if(rt.boneAutoSlot)
  Log("[hooks] anim_slot=auto：等本地 pawn 就绪后自动找骨骼对象%s",
      rt.boneSettings.slot>=0?"（槽已复用，只找骨架）":"并标定 vtable 槽");
 rt.camLive=cam::Start(rt.camSettings);
 rt.recoilLive=recoil::Start(rt.recoilSettings);
 rt.predLive=pred::Start(rt.predSettings);
 rt.vbobLive=vbob::Start(rt.vbobSettings);
 rt.punchLive=punch::Start(rt.punchSettings);
 // CreateMove hook 最后装：依赖 csgo_feel.sig.ini，缺文件就 fail-closed。
 rt.cmLive=cm::Start(rt.moduleDir, rt.cmSettings);
 if(rt.cmSettings.enabled) Log("[cm] %s", cm::Describe(cm::Get()));
 // 引擎 bob 采样：把六个 cl_bob* 的 ConVar*/ConVarRef* 当锚点交给 ebob。
 // 它自己找「同时引用这些 cvar 的函数」、挂钩调用点、再行为校验，失败就退回 vbob。
 if(rt.ebobSettings.enabled) {
  ebob::Anchor anchors[12];
  int anchorCount=0;
  static const char* kBobCvars[6]={"cl_bob","cl_bobcycle","cl_bobup","cl_bobamt_lat","cl_bobamt_vert",
                                   "cl_bob_lower_amt"};
  for(int i=0;i<6;++i) {
   FloatCvar cvar{};
   if(!BindFloatCvar(rt.client,kBobCvars[i],0,cvar)) continue;
   if(cvar.convar) anchors[anchorCount++]={reinterpret_cast<uintptr_t>(cvar.convar),kBobCvars[i]};
   if(cvar.ref) anchors[anchorCount++]={cvar.ref,kBobCvars[i]};
  }
  rt.ebobLive=ebob::Start(rt.client,anchors,anchorCount,rt.ebobSettings);
  Log("[ebob] %s", ebob::Describe(ebob::Get()));
 }
 Log("[hooks] 视线偏移=%d(0x%X) usercmd=%s", rt.eyeLive?1:0,
  rt.eyeSettings.offset>=0?rt.eyeSettings.offset:0,
  rt.ucmdProbe?(rt.ucmdLayout.valid?ucmd::Describe(rt.ucmdLayout):"待标定"):"关闭");
 Log("[hooks] 骨骼=%d(槽%d) 相机=%d 后坐=%d 预测=%d bob采样=%d aimpunch=%d(%s)",
  rt.boneLive?1:0, rt.boneSettings.slot, rt.camLive?1:0, rt.recoilLive?1:0, rt.predLive?1:0,
  rt.vbobLive?1:0, rt.punchLive?1:0, punch::SourceName(rt.punchLive?punch::CurrentSource():punch::Source::None));
}

void EngineHooksStop() {
 if(rt.cmLive) cm::Stop();
 if(rt.ebobLive) { ebob::Stop(); rt.ebobLive=false; }
 bone::Stop(); cam::Stop(); recoil::Stop(); pred::Stop(); vbob::Stop(); punch::Stop(); eye::Stop();
 view::Clear();
 rt.boneLive=rt.camLive=rt.recoilLive=rt.predLive=rt.vbobLive=rt.punchLive=false; rt.cmLive=false;
 rt.eyeLive=false; rt.boneSlotResolved=false; rt.boneProbeAttempts=0; rt.boneProbeAtMs=0;
}

DWORD WINAPI Worker(void*) {
 BobState state;
 RecoilSpring recoil;
 DeployAnim deploy;
 LocalGameState game{};
 bool active=rt.settings.enabled,keyWasDown=false,wasGrounded=false,focusedState=true;
 uint64_t lastFrameMs=0,focusPoll=0,heartbeat=0,testPublishAt=0,lastStateFailLog=0;
 int switchLog=0;
 // 服务端遥测：只信完整快照；丢失时回到本地 ini 默认值。
 Telemetry snap{};
 bool snapValid=false,serverSeen=false,fireSeeded=false;
 uint32_t lastSequence=0,lastSwitchSeq=0,lastFireSeq=0;
 float localSwitchAt=-1e9f,lastLocalFireAt=-1e9f,lastLatencyMs=-1.0f;
 float deployStartAt=-1e9f; uint64_t deployLogAt=0;
 bool pendingLocalSwitch=false;
 float pendingAmount=0.0f,pendingDuration=0.0f;
 // !feel test 回传
 bool testMode=false;
 uint32_t testSession=0,testSwitchCount=0,testFireCount=0;
 // 上一帧合成结果，供 test live 包使用。
 float lastX=0.0f,lastZ=0.0f,lastBobLat=0.0f,lastBobVert=0.0f,lastLower=0.0f,lastRecoil=0.0f;
 // 渲染帧钩子看门狗：装上但从没被 Present 调用（Vulkan / D3D12）时必须退回直接写。
 bool hookVerified=!rt.hookActive;
 uint64_t hookArmMs=0;
 while(WaitForSingleObject(rt.stop,2)==WAIT_TIMEOUT) {
  const auto nowMs=GetTickCount64();
  const float now=static_cast<float>(nowMs)*0.001f;
  float dt=lastFrameMs&&nowMs>lastFrameMs?static_cast<float>(nowMs-lastFrameMs)*0.001f:0.0f;
  dt=std::min(dt,0.05f);
  lastFrameMs=nowMs;

  // 渲染帧钩子看门狗：Present 一次都没被调用说明当前渲染后端不走 DXGI，
  // 这时再往 pending 里发布值就再也没人写了，必须退回工作线程直接写。
  if(rt.hookActive&&!hookVerified) {
   if(FrameHookFired()) {
    hookVerified=true;
   } else if(hookArmMs==0) {
    hookArmMs=nowMs;
   } else if(nowMs-hookArmMs>=3000) {
    hookVerified=true;
    rt.hookActive=false;
    AcquireSRWLockExclusive(&rt.applyLock);
    rt.hookLive=false;
    ReleaseSRWLockExclusive(&rt.applyLock);
    FrameHookStop();
    Log("渲染帧钩子 3 秒内未被调用（可能不是 D3D11），改回工作线程直接写 offset");
   }
  }

  // ---- 服务端遥测 ----
  // ReadTelemetry 自己做了 seqlock / 新鲜度 / NaN 校验；这里只信完整快照。
  // 服务端不在线（插件没装 / 刚重载 / 快照过期）时回到 ini 默认值。
  Telemetry cur{};
  const bool telemetryOk=ReadTelemetry(cur);
  bool telemetryFresh=false;
  if(telemetryOk) {
   if(!snapValid||cur.sequence!=lastSequence) {
    snap=cur;
    lastSequence=cur.sequence;
    snapValid=true;
    telemetryFresh=true;
   }
  } else {
   snapValid=false;
   serverSeen=false;
   fireSeeded=false;
  }
  const bool serverEnabled=!snapValid||snap.enabled!=0;
  const bool serverBob=!snapValid||snap.bob!=0;
  const bool serverQq=!snapValid||(snap.animFlags&kAnimQieqiang)!=0;
  const bool serverShangyang=!snapValid||(snap.animFlags&kAnimShangyang)!=0;
  const bool serverVmRecoil=!snapValid||(snap.animFlags&kAnimViewmodelRecoil)!=0;

  // 共享内存心跳：服务端用它显示「客户端已注入」。F8 本地轮询一直有效，
  // 窗口消息钩子已移除，所以不再上报 kFlagWindowHook。
  if(rt.stateLive&&nowMs-heartbeat>=1000) {
   heartbeat=nowMs;
   StateHeartbeat(kFlagLink|kFlagKeyInput);
  }

  // !feel test：服务端写 session/mode，客户端进入回传模式。
  uint32_t session=0;
  const bool testNow=rt.stateLive&&StateTestMode(session);
  if(testNow&&(!testMode||session!=testSession)) {
   testMode=true;
   testSession=session;
   testSwitchCount=0;
   testFireCount=0;
   testPublishAt=0;
   Log("[test] 客户端进入测量模式 session=%u",session);
  } else if(!testNow&&testMode) {
   testMode=false;
   Log("[test] 客户端退出测量模式");
  }

 // 焦点与按键的采样频率分开处理：焦点查询要过 USER32 的窗口锁，
 // 晚十几毫秒知道完全无所谓；按键必须跟手，保持 2ms 采样率。
 if(nowMs-focusPoll>=16) { focusPoll=nowMs; focusedState=Focused(); }
 const bool focused=focusedState;
 const bool key=focused&&(GetAsyncKeyState(rt.settings.toggleKey)&0x8000);
 if(key&&!keyWasDown) {
  active=!active;
  Restore(); BobReset(state); recoil.Reset(); deploy.Reset(); wasGrounded=false;
 }
 keyWasDown=key;

 // 本地直读：pawn 存活 + 武器状态都在同一帧内取完；拿不到就完全恢复原位。
 // 服务端插件在线时 enabled 是总闸：服务端关掉后客户端不能自行打开。
 if(!active||!focused||!serverEnabled) {
  Restore(); BobReset(state); recoil.Reset(); deploy.Reset(); wasGrounded=false;
  continue;
 }
 const bool stateOk=GameStateRead(game);
 if(!stateOk||!game.alive) {
  // 读取返回 false 代表连 pawn/关键字段都没读通（通常是 build/偏移不匹配）；
  // 每 10 秒提示一次，避免 500Hz 刷屏；死亡是正常状态，不报。
  if(!stateOk&&nowMs-lastStateFailLog>=10000) {
   lastStateFailLog=nowMs;
   Log("本地状态读取失败：检查 client.dll build / 偏移（可临时 allow_unverified_build=1）");
  }
  Restore(); BobReset(state); recoil.Reset(); deploy.Reset(); wasGrounded=false;
  continue;
 }

  const auto& s=rt.settings;

  // ---- 骨骼对象发现 / 槽标定 ----
  // 注入往往早于本地 pawn；每 3 秒最多试一次。
  // 先找「有 vtable 的 owner」再探针：SearchSkeleton 的 depth==1 命中是骨骼数组本身，
  // 它没有对象/vtable，不能拿来装写点。
  const bool wantsBone=rt.hooksEnabled&&rt.boneSettings.enabled&&!rt.boneSlotResolved&&
                       (rt.boneAutoSlot||rt.boneSettings.slot>=0);
  if(wantsBone&&GameStatePawn()&&(rt.boneProbeAtMs==0||nowMs-rt.boneProbeAtMs>3000)) {
   rt.boneProbeAtMs=nowMs;
   ++rt.boneProbeAttempts;
   std::vector<uintptr_t> roots{GameStatePawn()};
   std::vector<probe::SkeletonHit> hits;
   probe::SearchSkeleton(roots,rt.client,hits,8);
   Log("[hooks] 骨骼对象搜索：%u 个通过自证的候选（第 %d 次）",
    static_cast<unsigned>(hits.size()),rt.boneProbeAttempts);
   for(const auto& hit:hits)
    Log("[hooks]   owner=%p field+0x%X bones=%p count=%d layout=%d depth=%d evidence=%s",
     reinterpret_cast<void*>(hit.owner),hit.fieldOffset,
     reinterpret_cast<void*>(hit.skeleton.bones),hit.skeleton.count,
     static_cast<int>(hit.skeleton.layout),hit.depth,hit.skeleton.evidence.c_str());

   probe::SkeletonHit chosen{};
   bool haveChosen=false;
   for(const auto& hit:hits) {
    if(hit.depth<2||!hit.owner) continue;
    void** vtable=nullptr;
    if(!hook::ReadBytes(hit.owner,&vtable,sizeof(vtable))||!vtable) continue;
    if(!probe::VtableInModule(reinterpret_cast<uintptr_t>(vtable),rt.client)) continue;
    chosen=hit;
    haveChosen=true;
    break;
   }

   if(!haveChosen) {
    Log("[hooks] 没有找到带 vtable 的 owner（只有直接骨骼数组）；%s",
        rt.boneProbeAttempts>=3?"停止重试，换图或重启后再试":"3 秒后重试");
    if(rt.boneProbeAttempts>=3) rt.boneSlotResolved=true;
   } else {
    // 先把骨架交给骨骼模块，再决定槽。
    bone::SetSkeleton(chosen.skeleton,chosen.owner);
    int slot=rt.boneSettings.slot;
    if(slot<0) {
     const int frames=rt.boneSettings.slotProbeFrames;
     std::vector<bone::SlotProbe> probes;
     if(bone::ProbeSlots(reinterpret_cast<void**>(chosen.owner),2,40,frames,probes)) {
      slot=probe::PickPerFrameSlot(probes,frames);
      if(slot<0) {
       for(const auto& p:probes) if(p.perFrame) { slot=p.slot; break; }
      }
     }
     Log("[hooks] 槽标定结果 slot=%d（观察 %d 帧）",slot,frames);
    } else {
     Log("[hooks] 使用已确认/手工指定的槽 slot=%d，跳过探针",slot);
    }

    if(slot>=0) {
     rt.boneSettings.slot=slot;
     if(probe::SaveSlot(rt.moduleDir,slot))
      Log("[hooks] 已写入 csgo_feel.slots.ini：anim_slot=%d（下次启动直接复用）",slot);
     rt.boneLive=bone::Active();
     if(rt.boneSettings.writeEnabled) {
      if(bone::InstallWritePoint(reinterpret_cast<void**>(chosen.owner),slot))
       Log("[hooks] 每帧写入点已安装：原函数求值后写骨骼");
      else
       Log("[hooks] 每帧写入点安装失败；检查 slot 是否仍在 vtable 范围内");
     } else {
      Log("[hooks] anim_write=0：已确认 slot=%d，但不写骨骼；确认日志后改成 1",slot);
     }
    } else {
     Log("[hooks] 没有找到每帧一次的槽；本次不再重试（删 csgo_feel.slots.ini 或手工写 anim_slot 后重启）");
    }
    rt.boneSlotResolved=true;
   }
  }

  // 测试回传 / profile 组装：服务端切枪幅度和时长优先于 ini 逐类值。
  auto publishTestReport=[&](bool isSwitch,float amount,float duration) {
   if(!testMode||!rt.stateLive) return;
   TestReport report{};
   report.flags=kTestReportActive|(isSwitch?kTestReportSwitch:kTestReportLive);
   report.switches=testSwitchCount;
   report.fires=testFireCount;
   report.latencyMs=isSwitch?lastLatencyMs:-1.0f;
   report.duration=duration;
   report.amount=amount;
   report.deployRemaining=snapValid?snap.deployRemaining:0.0f;
   report.weaponClass=static_cast<uint32_t>(game.weapon);
   report.animHash=snapValid?snap.animHash:0;
   report.z=lastZ;
   report.x=lastX;
   report.bobLat=lastBobLat;
   report.bobVert=lastBobVert;
   report.lower=lastLower;
   report.recoil=lastRecoil;
   report.speed=game.speed;
   report.samples=testSwitchCount;
   StateTestPublish(report,isSwitch);
  };

  auto currentProfile=[&]() {
   SwitchProfile profile=
    rt.catalog.Get(static_cast<uint32_t>(game.weapon),0,static_cast<uint16_t>(game.itemDefIndex));
   if(snapValid) {
    if(std::isfinite(snap.qieqiangAmount)&&snap.qieqiangAmount>0.01f)
     profile.amount=std::clamp(snap.qieqiangAmount,0.0f,2.5f);
    if(std::isfinite(snap.qieqiangTime)&&snap.qieqiangTime>0.10f)
     profile.duration=std::clamp(snap.qieqiangTime,0.10f,2.0f);
   }
   return profile;
  };

  // ---- 切枪：active weapon handle 变化就是权威触发，和客户端预测的起枪动画同一帧。
  const bool qqOn=s.qieqiang&&serverQq;
  if(game.weaponChanged) {
   recoil.Reset();
   if(qqOn) {
    const SwitchProfile profile=currentProfile();
    deploy.Start(now,profile.amount,profile.duration);
    deployStartAt=now; deployLogAt=0;
    localSwitchAt=now;
    lastLatencyMs=-1.0f;
    pendingLocalSwitch=true;
    pendingAmount=profile.amount;
    pendingDuration=profile.duration;
    ++testSwitchCount;
    if(switchLog<8||switchLog%100==0)
     Log("切枪动画 本地起播 class=%u def=%u %.0fms",
      static_cast<unsigned>(game.weapon),game.itemDefIndex,profile.duration*1000.0f);
    ++switchLog;
   }
   // 只有写点真的装上了才启动曲线：否则只会在日志里空转。
   if(rt.boneLive&&bone::WritePointActive()) bone::OnWeaponChanged(static_cast<int>(game.itemDefIndex));

   // 一次切枪一行「为什么播 / 为什么不播」，把三个门禁分别写出来。
   // 有这行但 play=0，说明触发到了却被门禁挡住；完全没有这行，说明 weaponChanged 没触发。
   static int switchGateLog=0;
   if(switchGateLog<10) {
    ++switchGateLog;
    Log("[switch] weaponChanged def=%u cls=%u play=%d qieqiang=%d serverQq=%d",
     game.itemDefIndex,static_cast<unsigned>(game.weapon),(qqOn?1:0),(s.qieqiang?1:0),(serverQq?1:0));
   }
  }
  if(!qqOn) deploy.Reset();

  // 本地切枪 300ms 内没等到服务端回执：按误触/拾取处理，先发一条延迟 -1 的记录。
  if(pendingLocalSwitch&&now-localSwitchAt>0.30f) {
   if(testMode) {
    lastLatencyMs=-1.0f;
    publishTestReport(true,pendingAmount,pendingDuration);
   }
   pendingLocalSwitch=false;
  }

  // 服务端换枪序号：本地切换的回执，或拾取/自动切的补播。
  if(snapValid&&telemetryFresh) {
   if(!serverSeen) {
    serverSeen=true;
    lastSwitchSeq=snap.switchSeq;
   } else if(snap.switchSeq!=lastSwitchSeq) {
    const bool echo=(now-localSwitchAt)<0.60f;
    lastSwitchSeq=snap.switchSeq;
    if(echo) {
     lastLatencyMs=(now-localSwitchAt)*1000.0f;
     if(switchLog<8||switchLog%100==0)
      Log("切枪动画 本地→服务端确认 %.0fms（seq=%u）",lastLatencyMs,snap.switchSeq);
     if(pendingLocalSwitch&&testMode)
      publishTestReport(true,pendingAmount,pendingDuration);
     pendingLocalSwitch=false;
    } else if(qqOn) {
     const SwitchProfile profile=currentProfile();
     deploy.Start(now,profile.amount,profile.duration);
     lastLatencyMs=-1.0f;
     ++testSwitchCount;
     if(testMode) publishTestReport(true,profile.amount,profile.duration);
     if(switchLog<8||switchLog%100==0)
      Log("切枪动画 服务端触发（本地无输入 → 拾取/自动切）");
     ++switchLog;
    }
   }
  }

  // ---- 开火 / 上扬 ----
  const bool recoilOn=s.recoil&&WeaponClassShoots(game.weapon)&&serverShangyang&&serverVmRecoil;
  const bool punchLive=recoilOn&&snapValid&&(snap.punchFlags&kPunchLive)!=0&&
                       std::isfinite(snap.punchPitch)&&std::isfinite(snap.punchYaw);
  if(game.fired) {
   ++testFireCount;
   lastLocalFireAt=now;
   if(recoilOn&&!punchLive) recoil.Kick(s.recoilKick);
  }

  // 服务端 fireSeq 兜底：本地弹匣下降漏检（例如探针阻塞半秒）时补齐冲量。
  if(snapValid&&telemetryFresh) {
   if(!fireSeeded) {
    fireSeeded=true;
    lastFireSeq=snap.fireSeq;
   } else if(snap.fireSeq!=lastFireSeq) {
    const uint32_t shots=snap.fireSeq>lastFireSeq?snap.fireSeq-lastFireSeq:0;
    lastFireSeq=snap.fireSeq;
    if(shots>0&&shots<=16&&now-lastLocalFireAt>0.12f) {
     const float scale=snap.recoilScale>0.0f?std::clamp(snap.recoilScale,0.0f,3.0f):1.0f;
     if(recoilOn&&!punchLive)
      for(uint32_t i=0;i<shots;++i) recoil.Kick(s.recoilKick*scale);
     testFireCount+=shots;
    }
   }
  }

  float recoilOffset=0.0f;
  if(recoilOn) {
   if(punchLive) {
    // 真实后坐角：引擎自己按 view_punch_decay 回落，客户端只缩放跟随，不用弹簧。
    recoil.Reset();
    fireSeeded=true;
    lastFireSeq=snap.fireSeq;
    const float scale=snap.recoilScale>0.0f?std::clamp(snap.recoilScale,0.0f,3.0f):1.0f;
    recoilOffset=PunchToOffset(snap.punchPitch,s.punchGain*scale);
   } else {
    recoil.Update(dt,snapValid?std::clamp(snap.punchDecay,5.0f,60.0f):18.0f);
    recoilOffset=recoil.offset;
   }
  } else {
   recoil.Reset();
  }

  // ---- 引擎级层：后坐角累积、相机弹簧、骨骼曲线、预测比对。
  // 它们各自 fail-closed：模块没启用 / 没锚点时这些调用都是空操作。
  if(rt.recoilLive&&game.fired) feel::recoil::OnShot(game.weapon);
  if(rt.punchLive) punch::Tick(dt,GameStatePawn());
 if(rt.recoilLive) feel::recoil::Tick(dt);
  if(rt.camLive) cam::Tick(dt,game);
  // 骨骼动画只由写点（渲染线程）推进；工作线程再 Tick 会按 2ms 重复叠加。
  if(rt.predLive) pred::Observe(dt,game);
 // 引擎 bob 采样：每 tick 推进校验状态机；采样有效时相机上下起伏直接用引擎值。
 if(rt.ebobLive) rt.ebobSample=ebob::Poll(game.yaw,game.grounded?game.speed:0.0f);

  // ---- 手臂晃动（本地实测速度，客户端帧间隔积分）
  vbob::Sample bobSample{};
 // 相机与视模型共用同一个相位：只开相机时也必须推进，否则相位永远停在 0。
 if(rt.vbobLive&&(rt.vbobSettings.viewmodel||rt.vbobSettings.camera)&&serverBob) {
  bobSample=vbob::Tick(dt,game.grounded?game.speed:0.0f,game.strafe);
  wasGrounded=game.grounded;
  // 相机 bob 的真实写入口：写 pawn 的视线偏移（不是 viewmodel_offset）。
  // 相机上下起伏优先用引擎采样值（世界单位，和视线偏移同一量纲）；
  // 采样还没校验通过时退回 vbob 的自算相位，两者不叠加。
  const float cameraUp=(rt.ebobLive&&rt.ebobSample.valid)?rt.ebobSample.up:bobSample.cameraUp;
  if(rt.eyeLive&&rt.vbobSettings.camera) eye::Tick(GameStatePawn(),cameraUp);
  // 视线偏移还没标定时在这里自动标定：只读采样，Locked 之后才允许写。
  CalibrateEyeTick(game);
 } else if(s.bob&&serverBob) {
   // CS:GO legacy 默认值（0.33 / 0.14 / 21 / 0.98）；服务端在线时用 PlayerPrefs
   // 下发的同一组参数覆盖，!bob lower 20 这类命令重新生效。
   BobSettings bs;
   if(snapValid) {
    bs.lowerAmt=std::clamp(snap.lower,0.0f,45.0f);
    bs.amtLat=std::clamp(snap.lat,0.0f,2.0f);
    bs.amtVert=std::clamp(snap.vert,0.0f,2.0f);
    bs.bobCycle=std::clamp(snap.cycle,0.12f,2.0f);
    bs.bobUp=std::clamp(snap.bobUp,0.0f,1.0f);
    bs.shiftLeft=std::clamp(snap.shiftLeft,0.0f,3.0f);
    bs.shiftRight=std::clamp(snap.shiftRight,0.0f,3.0f);
    bs.newBob=(snap.bobFlags&kBobNewBob)!=0?1.0f:0.0f;
    bs.punchDecay=std::clamp(snap.punchDecay,5.0f,60.0f);
    bs.recoilScale=snap.recoilScale>0.0f?std::clamp(snap.recoilScale,0.0f,3.0f):1.0f;
   }
   BobUpdate(state,bs,dt,game.grounded?game.speed:0.0f,game.strafe);
   if(game.grounded!=wasGrounded) BobReset(state);
   wasGrounded=game.grounded;
  } else {
   BobReset(state);
   wasGrounded=false;
  }

  // ---- 合成：所有分量交给 compositor，工作线程只负责取数和写回。
  CompositeInputs in;
  in.baseX=rt.bx;
  in.baseZ=rt.bz;
  if(rt.vbobLive&&rt.vbobSettings.viewmodel) {
   // vbob 的横向量已经含 strafe，直接进 shift；lat 置 0 避免叠加两次。
   in.bobLat=0.0f;
   in.bobShift=bobSample.viewmodelRight;
   in.bobVert=bobSample.viewmodelUp;
   in.bobLower=bobSample.viewmodelLower;
  } else {
   in.bobLat=state.lat;
   in.bobShift=state.shift;
   in.bobVert=state.vert;
   in.bobLower=state.lower;
  }
  in.deployOffset=deploy.Sample(now);
  in.recoilOffset=recoilOffset;
  in.xScale=s.xScale;
  in.yScale=s.yScale;
  const CompositeOffsets composed=Compose(in);
  lastX=composed.x;
  lastZ=composed.z;
  lastBobLat=(in.bobLat+in.bobShift)*s.xScale;
  lastBobVert=in.bobVert*s.yScale;
  lastLower=in.bobLower*s.yScale;
  lastRecoil=in.recoilOffset*s.yScale;
  ApplyOffsets(composed);
  // 切枪曲线自检：曲线在播时，每 30ms 记一行「曲线值 -> 合成后的 z -> 是否真的写出」。
  // 没有这行就说明曲线压根没起播（不是写了没效果）；有这行但 z 不变，说明被夹紧/被覆盖。
  if(deploy.Playing(now)&&nowMs-deployLogAt>=30) {
   deployLogAt=nowMs;
   Log("[switch] t=%.0fms deploy=%.4f z=%.4f(base=%.3f) lower=%.3f write=%s",
    (now-deployStartAt)*1000.0f,in.deployOffset*s.yScale,composed.z,rt.bz,lastLower,
    rt.hookActive?(rt.hookLive?"render":"pending"):"direct");
  }
  // !feel test live 包：100ms 一次，服务端用它显示实时 offset / bob 分量。
  if(testMode&&nowMs-testPublishAt>=100) {
   testPublishAt=nowMs;
   publishTestReport(false,0.0f,0.0f);
  }
 }
 Restore();
 return 0;
}
}
bool HasInsecureFlag() {
 const wchar_t* cmd=GetCommandLineW();
 if(!cmd) return false;
 while(*cmd) {
  while(*cmd==L' '||*cmd==L'\t') ++cmd;
  if(!*cmd) break;
  std::wstring token;
  if(*cmd==L'"') {
   ++cmd;
   while(*cmd&&*cmd!=L'"') token.push_back(*cmd++);
   if(*cmd==L'"') ++cmd;
  } else {
   while(*cmd&&*cmd!=L' '&&*cmd!=L'\t') token.push_back(*cmd++);
  }
  if(_wcsicmp(token.c_str(),L"-insecure")==0) return true;
 }
 return false;
}

bool BobApplyStart() {
 if(!HasInsecureFlag()) {Log("Refusing client: -insecure required");return false;}
 auto client=GetModuleInfo("client.dll");if(!client) return false;
 wchar_t name[80];swprintf_s(name,L"Local\\csgo_feel_client_%lu",GetCurrentProcessId());
 rt.instance=CreateMutexW(nullptr,FALSE,name);if(!rt.instance) return false;
 if(GetLastError()==ERROR_ALREADY_EXISTS) {CloseHandle(rt.instance);rt.instance=nullptr;return false;}
 // 先读 ini：allow_unverified_build 必须在版本门禁之前生效。
 LoadSettings();
 rt.client=client;
 // 校验 build 再动本地内存：版本不符时整个本地状态层停用（除非显式放行）。
 if(!GameStateInit(client,rt.settings.allowUnverifiedBuild)) {
  Log("本地状态层未通过校验，bob/切枪/后坐全部停用");
  CloseHandle(rt.instance);rt.instance=nullptr;
  return false;
 }
 bool ok=BindFloatCvar(client,"viewmodel_offset_x",0x2536920,rt.x)&&
  BindFloatCvar(client,"viewmodel_offset_y",0x2536930,rt.y)&&
  BindFloatCvar(client,"viewmodel_offset_z",0x2536940,rt.z);
 if(!ok) {GameStateShutdown();Log("Offsets unavailable: no writes");
  CloseHandle(rt.instance);rt.instance=nullptr;return false;}
 rt.bx=*rt.x.value;rt.by=*rt.y.value;rt.bz=*rt.z.value;
 if(rt.settings.diagnostics) ReportCvars();
 rt.stateLive=StateOpen();
 EngineHooksStart();
 // 渲染帧钩子要在工作线程之前装好：装上了，工作线程只发布待写值，Present 里统一写入。
 if(rt.settings.renderHook) {
  rt.hookActive=FrameHookStart();
  if(rt.hookActive) { FrameHookSetTick(&ApplyFrame); Log("渲染帧钩子已接管 Present：offset 写入与引擎同帧"); }
  else Log("渲染帧钩子不可用（Vulkan / 无 D3D11 / 创建失败），退回 2ms 工作线程写入");
 } else {
  Log("render_hook=0：按 ini 关闭渲染帧钩子，使用 2ms 工作线程写入");
 }
 rt.stop=CreateEventW(nullptr,TRUE,FALSE,nullptr);
 // Worker code must not be unmapped by a FreeLibrary call under loader lock.
 HMODULE pinned=nullptr;
 GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_PIN,
  reinterpret_cast<LPCWSTR>(&BobApplyStart), &pinned);
 if(rt.stop) rt.thread=CreateThread(nullptr,0,Worker,nullptr,0,nullptr);
 if(!rt.thread) {
  if(rt.stop) {CloseHandle(rt.stop);rt.stop=nullptr;}
  FrameHookStop();rt.hookActive=false;
  CloseHandle(rt.instance);rt.instance=nullptr;
  GameStateShutdown();
  return false;
 }
 Log("Standalone local-state build; bob=speed, switch=weapon handle, fire=clip drop. F8 toggles. qieqiang=%d recoil=%d render_hook=%d",
  rt.settings.qieqiang?1:0, rt.settings.recoil?1:0, rt.hookActive?1:0);
 return true;
}
void BobApplyStop() {
 if(rt.thread) {
  SetEvent(rt.stop);
  WaitForSingleObject(rt.thread,2000);
  CloseHandle(rt.thread);rt.thread=nullptr;
 }
 FrameHookStop();
 rt.hookActive=false;
 EngineHooksStop();
 CloseTelemetry();
 StateClose();
 rt.stateLive=false;
 if(rt.stop) {CloseHandle(rt.stop);rt.stop=nullptr;}
 if(rt.instance) {CloseHandle(rt.instance);rt.instance=nullptr;}
 GameStateShutdown();
}
void BobApplyRestore() {Restore();}
bool BobApplyDiagnostics() {return rt.settings.diagnostics;}
}
