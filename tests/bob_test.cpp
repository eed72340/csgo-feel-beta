#define NOMINMAX
#include <windows.h>
#include "../client/src/bob.h"
#include "../client/src/telemetry.h"
#include <cmath>
#include <limits>
#include <cstdio>
int main() {
 feel::BobSettings settings;
 feel::BobState s;
 for(int i=0;i<1000;++i) feel::BobUpdate(s,settings,0.01f,0,0);
 if(s.phase!=0 || s.lat!=0 || s.vert!=0 || s.lower!=0) return 1;
 feel::BobUpdate(s,settings,0.01f,250,1);
 if(!(s.phase>0 && s.shift<0 && std::isfinite(s.lat))) return 2;
 float phase=s.phase;
 feel::BobUpdate(s,settings,std::numeric_limits<float>::quiet_NaN(),250,0);
 if(s.phase!=phase) return 3;
 feel::BobReset(s);
 if(s.phase || s.shift) return 4;
 // cl_bobup=1：垂直只向上，不再出现向下偏移（0.5 是对称）
 feel::BobSettings up;
 up.bobUp=1.0f;
 feel::BobState su;
 float minVert=0.0f, maxVert=0.0f;
 for(int i=0;i<400;++i){
  feel::BobUpdate(su,up,0.01f,250,1);
  if(su.vert<minVert) minVert=su.vert;
  if(su.vert>maxVert) maxVert=su.vert;
 }
 if(minVert < -1e-4f || maxVert <= 0.0f) return 13;
 auto file=CreateFileMappingW(INVALID_HANDLE_VALUE,nullptr,PAGE_READWRITE,0,128,L"Local\\csgo_feel_telemetry_v1");
 if(!file || GetLastError()==ERROR_ALREADY_EXISTS) return 5; // never overwrite a running server
 auto p=static_cast<feel::Telemetry*>(MapViewOfFile(file,FILE_MAP_WRITE,0,0,128));
 if(!p) return 6;
 feel::Telemetry result{};
 *p={}; p->magic=0x544C4546u;p->version=1;p->sequence=2;p->tick=GetTickCount64();p->alive=1;
 if(!feel::ReadTelemetry(result)) return 7;
 p->sequence=3;if(feel::ReadTelemetry(result)) return 8;
 p->sequence=4;p->tick=0;if(feel::ReadTelemetry(result)) return 9;
 p->tick=GetTickCount64();p->vx=std::numeric_limits<float>::quiet_NaN();
 if(feel::ReadTelemetry(result)) return 10;
 p->vx=0;p->cycle=std::numeric_limits<float>::quiet_NaN();
 if(feel::ReadTelemetry(result)) return 11;
 p->cycle=1;p->alive=0;if(feel::ReadTelemetry(result)) return 12;
 feel::CloseTelemetry();UnmapViewOfFile(p);CloseHandle(file);

 // v3：144 字节映射必须能读到 cl_bobup / cl_bob_params / cl_usenewbob
 auto file3=CreateFileMappingW(INVALID_HANDLE_VALUE,nullptr,PAGE_READWRITE,0,144,L"Local\\csgo_feel_telemetry_v1");
 if(!file3 || GetLastError()==ERROR_ALREADY_EXISTS) return 14;
 auto p3=static_cast<feel::Telemetry*>(MapViewOfFile(file3,FILE_MAP_WRITE,0,0,144));
 if(!p3) return 15;
 *p3={};p3->magic=0x544C4546u;p3->version=3;p3->sequence=2;p3->tick=GetTickCount64();p3->alive=1;
 p3->bobUp=0.75f;p3->bobFlags=feel::kBobParams|feel::kBobNewBob;
 if(!feel::ReadTelemetry(result) || std::fabs(result.bobUp-0.75f)>1e-5f || result.bobFlags!=p3->bobFlags) return 16;
 p3->bobUp=std::numeric_limits<float>::quiet_NaN();
 if(feel::ReadTelemetry(result)) return 17;
 feel::CloseTelemetry();UnmapViewOfFile(p3);CloseHandle(file3);
  // v4：160 字节映射必须能读到武器分类 / 标志 / 开火 tick / 冷却
 auto file4=CreateFileMappingW(INVALID_HANDLE_VALUE,nullptr,PAGE_READWRITE,0,160,L"Local\\csgo_feel_telemetry_v1");
 if(!file4 || GetLastError()==ERROR_ALREADY_EXISTS) return 18;
 auto p4=static_cast<feel::Telemetry*>(MapViewOfFile(file4,FILE_MAP_WRITE,0,0,160));
 if(!p4) return 19;
 *p4={};p4->magic=0x544C4546u;p4->version=4;p4->sequence=2;p4->tick=GetTickCount64();p4->alive=1;
 p4->weaponClass=1;p4->weaponFlags=feel::kWeaponAuto|feel::kWeaponHasNextAttack;
 p4->fireTick=123;p4->nextAttackDt=0.25f;
 if(!feel::ReadTelemetry(result) || result.version!=4 || result.weaponClass!=1 ||
    result.weaponFlags!=p4->weaponFlags || result.fireTick!=123 ||
    std::fabs(result.nextAttackDt-0.25f)>1e-6f) return 20;
 p4->nextAttackDt=std::numeric_limits<float>::quiet_NaN();
 if(feel::ReadTelemetry(result)) return 21;
 feel::CloseTelemetry();UnmapViewOfFile(p4);CloseHandle(file4);

 // v5：192 字节映射必须能读到 deploy / 射速 / 动画哈希 / 切换状态位
 auto file5=CreateFileMappingW(INVALID_HANDLE_VALUE,nullptr,PAGE_READWRITE,0,192,L"Local\\csgo_feel_telemetry_v1");
 if(!file5 || GetLastError()==ERROR_ALREADY_EXISTS) return 22;
 auto p5=static_cast<feel::Telemetry*>(MapViewOfFile(file5,FILE_MAP_WRITE,0,0,192));
 if(!p5) return 23;
 *p5={};p5->magic=0x544C4546u;p5->version=5;p5->sequence=2;p5->tick=GetTickCount64();p5->alive=1;
 p5->deployRemaining=0.30f;p5->cycleTime=0.10f;p5->animHash=0x12345678u;
 p5->switchFlags=feel::kSwitchDeploying|feel::kSwitchHasDeployTiming|feel::kSwitchHasCycleTime;
 if(!feel::ReadTelemetry(result) || result.version!=5 ||
    std::fabs(result.deployRemaining-0.30f)>1e-6f ||
    std::fabs(result.cycleTime-0.10f)>1e-6f ||
    result.animHash!=0x12345678u || result.switchFlags!=p5->switchFlags) return 24;
 p5->deployRemaining=std::numeric_limits<float>::quiet_NaN();
 if(feel::ReadTelemetry(result)) return 25;
 feel::CloseTelemetry();UnmapViewOfFile(p5);CloseHandle(file5);
 std::puts("PASS: bob idle/movement/invalid-dt/reset/cl_bobup; telemetry v1+v3+v4+v5 layout/coherent/odd-sequence/stale/NaN/dead");
}
