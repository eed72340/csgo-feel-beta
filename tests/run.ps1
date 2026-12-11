$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
dotnet run --project "$PSScriptRoot\FeelTests.csproj" -c Release
if ($LASTEXITCODE -ne 0) { throw 'Movement policy tests failed' }
# Reuse the project's MSVC/SDK environment discovery (also rebuilds client).
. "$root\client\build.ps1"
# The dot-sourced build sets $root to its own client directory.
$root = Split-Path $PSScriptRoot -Parent
$out = "$root\client\build"

& $cl /nologo /std:c++20 /utf-8 /EHsc /MT /W4 "$PSScriptRoot\bob_test.cpp" "$root\client\src\bob.cpp" "$root\client\src\telemetry.cpp" "/Fo:$out\" "/Fe:$out\bob-test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Native tests failed to compile' }
& "$out\bob-test.exe"
if ($LASTEXITCODE -ne 0) { throw "Native tests failed: $LASTEXITCODE" }

# 手感动画层（切枪下沉回弹 / 上扬弹簧 / 触发去重）是纯逻辑，单独编译单独跑。
& $cl /nologo /std:c++20 /utf-8 /EHsc /MT /W4 "$PSScriptRoot\anim_test.cpp" "$root\client\src\anim.cpp" "/Fo:$out\" "/Fe:$out\anim-test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Animation tests failed to compile' }
& "$out\anim-test.exe"
if ($LASTEXITCODE -ne 0) { throw "Animation tests failed: $LASTEXITCODE" }

# 开火预测回执闸门：本地按下 / 服务端确认 / 超时撤销，纯逻辑单独跑。
& $cl /nologo /std:c++20 /utf-8 /EHsc /MT /W4 "$PSScriptRoot\fire_gate_test.cpp" "$root\client\src\fire_gate.cpp" "/Fo:$out\" "/Fe:$out\fire-gate-test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Fire gate tests failed to compile' }
& "$out\fire-gate-test.exe"
if ($LASTEXITCODE -ne 0) { throw "Fire gate tests failed: $LASTEXITCODE" }

# 切枪状态机：本地先播 / 服务端确认 / deploy 重定时 / 拾取补播 / 超时撤销。
& $cl /nologo /std:c++20 /utf-8 /EHsc /MT /W4 "$PSScriptRoot\switch_state_test.cpp" "$root\client\src\switch_state.cpp" "$root\client\src\anim.cpp" "/Fo:$out\" "/Fe:$out\switch-state-test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Switch state tests failed to compile' }
& "$out\switch-state-test.exe"
if ($LASTEXITCODE -ne 0) { throw "Switch state tests failed: $LASTEXITCODE" }

# 合成层：x/z 公式、抵消、夹紧边界。
& $cl /nologo /std:c++20 /utf-8 /EHsc /MT /W4 "$PSScriptRoot\compositor_test.cpp" "$root\client\src\compositor.cpp" "/Fo:$out\" "/Fe:$out\compositor-test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Compositor tests failed to compile' }
& "$out\compositor-test.exe"
if ($LASTEXITCODE -ne 0) { throw "Compositor tests failed: $LASTEXITCODE" }

# 逐武器 profile：内置实测基准、ini 全局/逐类覆盖、动画哈希优先级。
& $cl /nologo /std:c++20 /utf-8 /EHsc /MT /W4 "$PSScriptRoot\weapon_catalog_test.cpp" "$root\client\src\weapon_catalog.cpp" "/Fo:$out\" "/Fe:$out\weapon-catalog-test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Weapon catalog tests failed to compile' }
& "$out\weapon-catalog-test.exe"
if ($LASTEXITCODE -ne 0) { throw "Weapon catalog tests failed: $LASTEXITCODE" }

# 版本自适应：schema 描述符解析 + 解析器签名（读到错字段/猜错地址必须在这里掉）。
& $cl /nologo /std:c++20 /utf-8 /EHsc /MT /W4 "$PSScriptRoot\schema_offsets_test.cpp" "$root\client\src\schema_offsets.cpp" "/Fo:$out\" "/Fe:$out\schema-offsets-test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Schema offsets tests failed to compile' }
& "$out\schema-offsets-test.exe"
if ($LASTEXITCODE -ne 0) { throw "Schema offsets tests failed: $LASTEXITCODE" }

# 引擎 hook 原语：多槽 vtable 单表还原、ABI 安全 stub、并发 ProbeSlots。
# 这三项是骨骼写入链路的根，必须每次回归都跑。
& powershell -NoProfile -ExecutionPolicy Bypass -File "$root\client\host\build-hook-test.ps1"
if ($LASTEXITCODE -ne 0) { throw 'hook-test 编译失败' }
& "$root\client\build\hook-test.exe"
if ($LASTEXITCODE -ne 0) { throw "hook-test 失败: $LASTEXITCODE" }

# 离线适配工具：保证 schema-probe 始终可编译（运行时参数是游戏目录，不给路径就不跑）。
& powershell -NoProfile -ExecutionPolicy Bypass -File "$root\client\host\build-schema-probe.ps1"
if ($LASTEXITCODE -ne 0) { throw 'schema-probe 编译失败' }
