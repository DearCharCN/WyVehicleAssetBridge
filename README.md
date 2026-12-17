# WyVehicleAssetBridge

在 3ds Max 2025 与 UE5 编辑器之间双向同步载具网格、参考骨架和车身碰撞。Max 原生 GUP 通过本机 TCP 连接 UE Editor 插件，双方读取内存中的场景与资产。接收和撤销均在接收端完成，由使用者决定何时保存文件。

## 使用载具面板

1. 启动 Max 和启用了插件的望月 UE 工程。多个 Max 进程可以同时连接同一个 UE 编辑器。Max 底部状态栏和 **望月载具工具 → 载具资源桥接** 面板都可查看状态、重新连接或断开。关闭面板后连接仍然有效。默认端口为 `127.0.0.1:51976`，每个端口由一个 UE 编辑器监听。
2. 选择或输入载具类型，填写载具名和变体名，点击 **应用并比对**。类型列表会隐藏共用资源目录 `CommonVH`。变体默认为 `Base`。这三个字段随当前 Max 场景保存。目标目录为 `Content/Vehicle/{载具类型}/{载具名}/{载具名}_{变体名}/`。
3. 目标目录为空，或仅预放了 `Texture/`、`MaterialInstance/` 下的资源时，可以 **首次创建资源**。日常编辑后点击 **重新比对**。资源大纲分为**骨骼、骨骼网格体、静态网格体、碰撞体**。在类别、部位或单个 LOD 行点击 **Max → UE** 或 **UE → Max**，也可以多选后用右键一次同步。双击行展开或折叠。点击 **在大纲中选中** 列的 **选中**，Max 场景资源管理器会展开对应的层级并滚到该骨骼、LOD 网格或碰撞子节点。
4. 在 **碰撞 → 构建 BodyCollider** 选择 **整体凸包** 或 **上下凸包**。上下凸包可输入或左右拖动切面高度，在 Max 视口中检查半透明白色切面，然后点击 **生成**。要更新 UE 物理资产，请在大纲的 **BodyCollider** 父行点击 **Max → UE**。
5. 要将现有网格原位替换为凸包，在 Max 视口选中一个或多个网格，点击右键菜单中的 **塌陷为 UE 碰撞体**。每个对象独立生成一个凸包，失败项保留原网格。一次 **Ctrl+Z** 可恢复整批对象。此命令可以在桥接面板关闭时使用，结果只写入 Max 场景。
6. 在桥接面板的 **重新比对** 左侧点击 **自动蒙皮**，展开详细信息核对各 LOD 部件与现有 `Root` 骨架的映射。左右前门的 Skin 各登记门、窗、后视镜和门父骨四根骨骼，门网格顶点初绑同侧 `A_Door`。名称含 `Spoiler` 的 LOD 网格登记参考尾翼的四根骨骼。新建蒙皮时，匹配 SportCar_106_06 拓扑的尾翼使用参考的逐顶点权重，其他尾翼全部初绑 `A_Spoiler`，供后续手调。已有 Skin 的门和尾翼会补齐缺骨并保留已有权重。点击 **应用蒙皮修正** 执行，整批可用一次 **Ctrl+Z** 撤销。此功能内置于 Max 插件，可离线使用。

在 Max 视口选择一个或多个模型，在面板点击 **发送到 Blender**。工具会单独打开 Blender 编辑窗口。改完后选择要回传的模型，点击 3D 视图顶部的 **送回 Max**。原 Max 节点的基础网格会更新为可编辑多边形，保留父子层级、轴心、原材质和支持的修改器，整批可用一次 **Ctrl+Z** 撤销。保持原 Max 场景打开，可以多次往返。此功能可离线使用。

Blender 编辑的是第 0 帧的基础网格及 Skin 绑定姿势。修改拓扑后，在原骨骼对应的顶点组中为新增顶点分配权重，回传时按顶点归一化。Blender 中的材质槽对应 Max 原面材质 ID，着色器仍由 Max 管理。回传前会核对来源场景和网格，避免覆盖两端同时作出的编辑。世界空间修改器，或在 Skin 下方还有其他修改器的网格，会在发送时提示处理。

UE 底栏显示 **未连接**、**Max已连接** 或当前连接数。点击小三角可查看每个 Max 的 `车辆名_PID`，也可以单独断开某个进程。正常关闭任一端，对端会更新状态。连接每 3 秒发送心跳，连续 15 秒失去响应后判为断线。在 Max 中点击 **重新连接** 可恢复已断开的连接。

多个 Max 同时操作同一个 UE 时，按请求到达顺序执行。等待中的 Max 会在进度窗显示排队位置，点击 **取消** 可撤回本次任务并保留连接。获得执行权后，取消按钮消失；可直接执行的任务从一开始就没有取消按钮。若其他进程在排队期间更改了待写入的同一项，写入前的版本检查会提示重新比对。

首次创建、重新比对、双向同步和构建车身凸包时，UE 会在开始处理请求前打开进度窗，显示当前步骤。UE 准备好返回给 Max 的结果后，窗口自动关闭。

**高级选项**默认收起。下表的设置分别作用于车身整体、上下分层中的每个凸包，以及单独的尾翼。生成成功后，设置随当前 Max 场景保存。降低顶点上限或增大容差可以减少凸包顶点，也可能让局部轮廓落在碰撞体外。

| 高级选项 | 初始值 | 输入方式 |
| --- | --- | --- |
| 每个凸包的最大顶点数 `MaxHullVertices` | `-1` | 非正的 32 位整数表示不限。限制顶点时可填 4 至 2147483647 |
| 最短边容差 `DegenerateEdgeTolerance` | `0` cm | 非负数。UE 在添加新点会产生过短边时尝试跳过该点 |
| 绝对距离阈值 `SkipAtHullDistanceAbsolute` | `0` cm | 非负数。跳过距离当前凸包表面过近的候选点 |
| 相对距离阈值 `SkipAtHullDistanceAsFraction` | `2e-7` | 非负比例，例如 `0.01` 表示该凸包尺度的 1%，也可大于 1 |

三个容差字段各自填 `0` 可关闭该项。绝对和相对距离阈值同时启用时，UE 将比例换算为距离，再取两者中较大的值。

| 大纲中的操作对象 | UE 资产（相对车辆目录） | 一次同步的范围 |
| --- | --- | --- |
| 骨骼 | Base 为 `Skeleton/SKEL_{载具名}`，其他变体为 `Skeleton/SKEL_{载具名}_{变体名}` | 整棵参考骨架的层级和参考姿势。旧车继续使用已有的 `_Base` 骨骼，同目录两份并存时按车身绑定选择 |
| `LODx_` 下的 `Hub_####`、`Tire_####`、`HubF_####`、`HubB_####`、`TireF_####`、`TireB_####`、`BrakeF`、`BrakeR`、`BrakeB` | `StaticMesh/SM_{部件名}`，例如 `SM_HubF_0000` | 单个部件的一个 LOD，旧车可继续同步到原有无前缀资产 |
| `LODx_Body`、`LODx_DoorModelFL` 等蒙皮部件 | `SkeletalMesh/SK_{载具名}` | 共用骨骼网格中当前部件的一个 LOD |
| `BodyCollider` | `PhysicsAsset/PHYS_{载具名}_Body` | 挂在 Body 骨骼的整组凸包 |

新建的骨骼网格和静态网格按 UE 的屏幕大小切换 LOD。屏幕大小达到 `1.1` 时显示 LOD0，达到 `0.7` 且小于 `1.1` 时显示 LOD1，小于 `0.7` 时进入 LOD2。若导入了 LOD3 或更远层级，继续按各自的阈值切换。只有一两级的网格停在已有的最后一级。后续同步网格会保留 UE 中手调的切换阈值。

首次创建时，车身骨骼网格的 **Physics Asset（物理资产）** 指向本车的 `PHYS_`，物理资产的 **Preview Mesh（预览网格体）** 指回本车的 `SK_`。新建的 `Body` 刚体使用 **Simulated（模拟）**，碰撞复杂度为 **将简单碰撞用作复杂碰撞**。旧物理资产若打开时提示使用 Cube，遇到删除缺失骨骼刚体的询问请选择 **取消**。在物理资产编辑器的 **预览网格体** 中选择本车 `SK_`，点击 **应用到资产**，再保存物理资产。

新建或同步 `BodyCollider` 时，UE 会刷新用于计算车身包围盒的刚体列表。如果旧车的蓝图预览中车身闪烁、只剩车轮，先打开本车的 `PHYS_{载具名}_Body`，再关闭并重新打开车辆蓝图标签即可恢复预览。

**首次创建**同时由 UE 生成两张可编辑的蓝图。以 `SportsCar106` 为例，Base 变体生成 `Blueprint/BP_SportsCar106` 和 `AnimBlueprint/ABP_SportsCar106`，Sport 变体则生成 `BP_SportsCar106_Sport` 和 `ABP_SportsCar106_Sport`。普通网格同步会保留蓝图中的手工设置。

车辆蓝图继承望月工程的 `WYAutomobileCS`。新车的 **自动占有 AI** 为 **禁用**，使用 `FGearOrbitCamera` 提供第三人称视角。前轴最大转角为 **60°**，前后轴均启用手刹。

默认 FGear 骨骼网格组件使用本车的 `SK_` 资产和动画蓝图。前轴的 `HubF_0000`（前轮毂）、`TireF_0000`（前胎皮）挂在 `D_WheelFL`、`D_WheelFR`。后轴的 `HubB_0000`（后轮毂）、`TireB_0000`（后胎皮）挂在 `D_WheelBL`、`D_WheelBR`。某轴缺少专用部件时，使用对应的通用 `Hub_0000` 或 `Tire_0000`。每根轴的 FGear 半径和宽度取自该轴胎皮的 LOD0 源顶点，以米存储。

首次创建和手动补建的轮毂、胎皮和刹车钳均使用望月工程的 `SyncedStaticMeshComponent`。左侧 `FL`、`BL` 组件相对各自挂点绕 Z 轴旋转 180°（Yaw），右侧旋转为零。四个轮位的相对位置均为零，缩放均为一。供 FGear 使用的轮骨骼应在车身空间中统一轴向，左侧的安装翻转由这些可视组件承担。

车辆蓝图使用一个 `LODSyncComponent`。车身骨骼网格体 `Mesh Component` 是唯一的 `Drive`，轮毂、胎皮、刹车钳和其他支持 LOD 同步的网格设为 `Passive`。手动补建的轮组部件也会加入跟随列表。组件自动选择 LOD，档数由车身决定。如果车身只有 LOD0，跟随部件也只会使用 LOD0。

前后轴的刹车钳静态网格可以独立省略。提供 `BrakeF` 时，蓝图会将 `SM_BrakeF` 挂到 `D_BrakeFL` 和 `D_BrakeFR`。后轴同理，支持 `BrakeR` 和旧命名 `BrakeB`。省略某轴的模型时，蓝图跳过该轴的刹车钳组件。所有车辆都必须保留 `D_BrakeFL`、`D_BrakeFR`、`D_BrakeBL`、`D_BrakeBR` 四个骨骼。

需要补建单个组件时，在望月车辆蓝图编辑器顶部、调试对象选择框右侧点击 **望月载具工具** 的汽车图标。选择 **创建 Hub**、**创建 Tire** 或 **创建 Brake**，再选择 **FL / FR / BL / BR**。菜单使用与首次创建相同的网格和骨骼挂接规则。当前蓝图或父类已配置该部件和轮位时，对应选项会置灰。创建后可按 **Ctrl+Z** 撤销，完成编辑后手动保存蓝图。

在同一菜单选择 **打开载具预览器**，工程的载具预览器会自动选中当前车辆蓝图。只读蓝图也可以预览。未安装桥接插件时，可在 **WY 生产管线 → 车辆 → 模块工作区 → 载具预览器** 中打开预览器，再选择车辆。

在同一菜单点击 **创建灯光**，可以一次补齐左右前大灯和挂在各自灯下的光晕。工具读取当前蓝图的 `Mesh Component`，复用已有的 `fx_HeadL` 和 `fx_HeadR`。缺少插槽时，优先在 `D_Headlight_L` 和 `D_Headlight_R` 上创建零偏移、零旋转的插槽。缺少专用灯骨时，工具从 LOD0 的灯罩网格估算插槽位置。请在俯视和侧视图中核对坐标，必要时输入位置（厘米），确认后挂到 `Body` 骨骼。共用骨架的车型会将估算的插槽保存在各自的骨骼网格上。取消预览不会写入资产。

新组件采用 `BP_SportsCar106` 的默认配置。两盏可移动聚光灯都带有 `WY.Light.Head` 标签，使用 `/Game/Vehicle/CommonVH/IES/IES_CarLight_01`、30 lm、sRGB `#F3F7FF`、内外锥角 15° / 35° 和体积散射强度 0.25。灯光相对插槽偏移约 (4.732, 0, 0.486) cm，俯仰角为 -3°。

| 前大灯 | 衰减半径 | 镜面反射倍率 | 光晕子组件 | 光晕相对灯光的偏移（cm） |
|---|---:|---:|---|---|
| `HeadLight_L` | 1000 cm | 0.03 | `Flare_L` | (-3.779, -0.745, -0.458) |
| `HeadLight_R` | 500 cm | 0.05 | `Flare_R` | (-3.779, 0.745, -0.458) |

光晕为可移动的 `MaterialBillboardComponent`，使用 `/Game/Vehicle/CommonVH/MaterialInstance/MI_HeadLightFlare`，俯仰角为 -90°，世界空间尺寸为 20 × 300 cm。已有灯光时可以单独补齐缺少的光晕，工具保留已有组件的手调参数。配置完整后菜单置灰。可按一次 **Ctrl+Z** 撤销本次创建。按完成提示手动保存改动的蓝图、骨架或骨骼网格。

新建的动画蓝图按轮位读取 FGear 车轴数据。每个轮位的位移始终驱动 `D_Brake`，旋转始终驱动 `D_Wheel`。首次创建支持在 UE 一次撤销，由使用者手动保存资产。

网格通过 Max SDK 和 UE 编辑器源网格直传，包括有向三角形、位置、逐面角 UV、颜色、法线、切线及蒙皮权重。已匹配部件的归属保存在 UE 的逐 LOD 编辑器源数据中。遇到缺少可靠归属的旧资产，面板显示“待匹配”。几何修改请先在对应编辑器的工具中接受或提交到资产，再刷新比对。关卡实例上的涂色不参与同步。

在 Max 的望月载具工具里，点击 **重新比对** 右侧的 **创建标准材质**，会将 `M_Vehicle_Standard` 放入当前材质编辑器。ID 1–10 依次为 `MI_CarPaint`、`MI_Body`、`MI_Interior`、`MI_Hub`、`MI_Glass`、`MI_Light`、`MI_Carbon`、`MI_Common`、`MI_Seat`、`MI_SteerWheel`。工具从场景中已有的匹配材质复制着色参数与贴图，重名 Body 取 ID 2。原标准材质的 ID 1–8 可直接沿用。使用参考车的旧 `M_Sports_006` 时，换材质前需将旧面 ID 8、9、10、11、12 分别映射到新 ID 9、10、7、2、8。

**导入 UE 前检查**可在离线时使用。工具在第 0 帧检查导出网格、Skin 权重、UV 和切线、LOD 命名与层级、骨骼局部轴向和缩放、Root 与 Body 的世界坐标、十槽材质及逐面 ID。双击报告中的对象可在 Max 内选中。首次创建蓝图所需的车轮、轮位和 LOD 会单独列出。

**网格材质槽**按面实际用到的材质同步。标准十槽中只有两种材质被面使用时，UE 只导入这两槽。同一 UE 网格资产上的各部件和 LOD 共用材质槽表，最后一个使用者改用其他材质时才移除原槽。Max 使用 `MI_{用途}`，UE 使用当前变体目录下的 `MaterialInstance/MI_{车名}_{用途}`。例如，`SportsCar106` 的 Max 材质 `MI_Seat_Front` 对应 UE 资源 `MI_SportsCar106_Seat_Front`，部位名中的下划线完整保留。旧场景中不带 `MI_` 前缀的材质继续按原名匹配。

首次创建实例时，插件按用途从上到下匹配父材质，关键字不区分大小写。父材质均位于 `Content/Material/Vehicle/`。目标路径已有材质时直接复用。以后的双向同步只处理网格引用、材质槽和逐面分配。

| Max 材质名包含 | 新实例的父材质 |
| --- | --- |
| `CarPaint` | `M_Vehicle_CarPaintWY_Master` |
| `Glass` | `M_Vehicle_Glass_Master` |
| `Carbon` | `M_Vehicle_CarbonFiber_Master` |
| 其余名称 | `M_Vehicle_PBR_BaseMat` |

普通 PBR 的参数与贴图路径规则统一定义在 UE 插件中。Max 首次创建时发送网格及其材质槽名，由 UE 创建实例并按下表从当前变体的 `Texture/` 查找 Texture2D。UE 的贴图赋值页签也使用这套规则。

| 实例参数 | 对应贴图 |
| --- | --- |
| `Color_Tex` | `T_{车名}_{用途}_D` |
| `M_Tex` | `T_{车名}_{用途}_MRO` |
| `Normal_Tex` | `T_{车名}_{用途}_N` |

创建时缺少贴图的参数会继续继承父材质默认值。材质实例只保存已找到的贴图覆盖，不写入桥接插件附加数据。之后可在 UE 的贴图赋值页签中按上表规则重新查找并补上贴图。

**在 UE 中给材质赋贴图**。在内容浏览器打开具体载具变体的目录或其子目录，从 **工具 → 望月载具工具** 打开窗口，进入 **贴图赋值到材质** 页签。面板检查当前车辆的 `MaterialInstance/`，列出直接使用 `M_Vehicle_PBR_BaseMat` 的实例中已有对应贴图、但当前引用与上表不同的字段。每行可预览推荐贴图。点击行内的 **应用**，或多选后右键 **应用**，即可更新选择的字段。成功的行会显示 **已应用**，点击 **刷新** 后只列出仍待处理的字段。批量赋值支持一次撤销，保存时机由使用者决定。

UE → Max 使用 UE 网格当前的槽名和面分配。已有 ID 对应的材质改名时保留其着色参数。新引用的 ID 在目标网格上得到可编辑的占位材质。其他节点共用原材质时，原材质继续供这些节点使用。材质槽改名、换绑和逐面分配变化都参与“有差异”判断。

在 UE 新增的槽即使还没有指定材质，只要已有面使用它，回传时也会在 Max 建立占位。若槽还未命名，桥接会生成 `Material_<编号>`。Max 的 Multi/Sub-Object 可编辑槽编号上限为 60000；超出范围的原始面 ID 仍可随网格传输。如果 Max 无法用现有槽表达该面的分配，本次回传会提示原因并回滚。

UE 5.8.4 自带的骨骼网格刷色工具提交笔划时，会把整个 LOD 的 8 位颜色写回源网格。如果邻近部件原有浮点颜色无法用 8 位精确表示，它也可能显示“有差异”。桥接按资产实际保存到内存的颜色逐面角比较。

骨骼网格在 Max 中以第 0 帧参考姿势提取，需能从 Skin 明确对应到基网格。遇到额外的蒙皮修改器栈、无法表达的剪切，或删除仍有权重引用的骨骼，会在面板提示原因。**构建 BodyCollider** 单独读取当前帧的 LOD0 几何，允许未蒙皮的网格。Max 原有的凹形碰撞传到 UE 后会变为凸包，大纲仍会标记差异；接收 UE 的结果后，Max 可用一次撤销找回原网格。

逐部件身份及 UV 通道数随编辑器源资产保存。Windows Cook 实测打包后可正常加载骨骼网格及其 LOD，成品中已剥离这部分编辑器源数据。当前支持 LOD0 至 LOD7 的显式源网格。整车比对会读取完整源数据，大车型在此期间会占用编辑器主线程，每个 TCP 消息的上限为 256 MiB。

## 批量替换车辆静态网格体组件并配置 LOD 同步

在 UE 的 **工具 → 望月载具工具 → 批量处理工具（程序用）** 中，点击 **替换所有车辆蓝图的StaticMeshComponent为SyncedStaticMeshComponent**。工具递归扫描 `/Game/Vehicle`，按 `WYAutomobileCS` 继承关系识别车辆，按完整包路径区分同名蓝图。当前内容浏览器目录不影响扫描范围。

工具只替换本地组件树中的普通 `StaticMeshComponent`，包括手动添加的车牌。已有的同步静态网格和其他自定义子类保留原类型。替换时保留网格组件名称、挂接关系和原有属性。

每辆车都会检查 LOD 同步，即使没有静态组件需要替换。工具优先复用已有的 `LODSyncComponent`，缺少时创建，按实际组件更新驱动和跟随列表。同步使用自动档数和自动切换（`NumLODs = -1`、`ForcedLOD = -1`、`MinLOD = 0`），保留自定义 LOD 映射。如果发现多个同步组件或找不到车身，面板会列出原因并跳过该车。成功的修改可一次撤销，检查后请手动保存。

## 在 UE 中制作交通资产

在内容浏览器中打开车型变体目录或其子目录，进入 **工具 → 望月载具工具 → 交通资产**。下表以 `SportsCar106_Base` 为例。非 Base 变体会在输出资产名和配表车型名中加入变体后缀。

| 步骤 | 操作结果 |
| --- | --- |
| 烘焙整车静态网格 | 点击 **创建网格体** 或 **更新网格体**，按车辆蓝图的参考姿势合并车身与四个车轮上装配的部件。每个部件独立选取 LOD3，缺少时依次取 LOD2、LOD1、LOD0。输出为 `StaticMesh/SM_SportsCar106_Traffic_LOD3`。 |
| 配置交通车辆 | 点击 **写入配表**，在 `/Game/WorldLogic/Traffic/DA_WYTrafficSettings` 的 `Vehicles` 中新增或更新同名车型。`HighActor` 使用车型目录下的 `Blueprint/BP_SportsCar106`，`ProxyMesh` 使用第一步的整车网格。若配表中有 `VehicleMesh` 字段，也会填入该车型的车身骨骼网格。 |

写入前，工具会检查车辆蓝图的 `Mesh Component` 实际使用的车身骨骼网格体。请在该网格体上设置 **Physics Asset**，仅设置组件的 **Physics Asset Override** 无法通过检查。缺少网格体或物理资产时，工具会提示原因，保留原表并跳过代理蓝图的创建。第一步烘焙不受影响。

`LowActor` 使用 `/Game/WorldLogic/Traffic/Vehicles/BP_Traffic_SportsCar106_Proxy`。写入配表时会复用已有的代理蓝图，缺少时会以 `WYTrafficProxyCS` 为父类创建。

每步的改动都支持在 UE 中撤销、重做。确认结果后，使用编辑器的保存操作写入资产。

## 项目布局

```text
3ds_plugins/
  WyVehicleAssetBridge/         Max 插件源码、CMake 与包描述
  build/
    latest/WyVehicleAssetBridge/  最新成功构建的 Max 插件包
    dependencies/            本机 SDK 缓存
    cmake/                   增量编译缓存
    logs/                    每次构建日志
ue_plugins/
  WyVehicleAssetBridge/         UE 插件源码与 .uplugin 描述
  build/
    latest/WyVehicleAssetBridge/  最新成功构建的 UE 插件包
    logs/                    每次构建日志
.agents/skills/wy-vehicle-publish/  项目级 AI 插件发布指南
src/WyVehicleAssetBridgeManager/   Windows 图形界面、命令行与插件发布源码
tests/                       Manager 构建发布测试、Max 碰撞法线测试和 UE 桥接集成测试
WyVehicleAssetBridgeManager.exe    双击进入环境配置与发布插件界面
build_and_deploy.ini          配置程序在本机生成，Git 忽略
```

两侧任意层级的 `build/` 均被 Git 忽略。源码目录中的 UE `Binaries/`、`Intermediate/` 等生成目录也被忽略。构建产生的 `staging/` 在成功后清理，失败时保留用于诊断。

## 环境和配置

双击根目录的 **WyVehicleAssetBridgeManager.exe**。INI 中某项路径为空，或者本机还没有 INI 时，程序会尝试定位 UE5 和 3ds Max 2025，并查找下面四项依赖。望月工程使用“选择路径”指定 `.uproject`。UE5 和 Max 的自动检测结果也可以用“选择路径”更改。

已有配置值时只检查该值；如果路径失效，界面保留原值并显示原因。要重新自动查找某一项，可以清空 INI 中该项的值后重新打开配置程序。

程序会检测 CMake、3ds Max 2025 SDK、Windows SDK 10.0.22621.0 以及 Visual Studio 2022 的 MSVC v143 x64 工具链。检测范围包括常用安装目录、注册表、环境变量、Visual Studio 实例和本项目已有的 Max SDK 缓存。缺少某项时，点击对应的“自动安装”，按 Windows 的提示授权。安装结束后程序会再次检测。

七项通过后，程序会在 EXE 旁自动创建第一份 `build_and_deploy.ini`。修改已有配置时，点击“保存配置”生效。该文件仅保存在本机。桌面工具的源码位于 `src/WyVehicleAssetBridgeManager/`，开发者可运行该目录的 `build.ps1` 重新生成 EXE。

插件编译需要 UE5 对应的 C++ 构建环境、CMake 3.21 以上、Visual Studio 2022 的 v143 C++ 工具链，以及 3ds Max 2025 SDK。Max 插件固定针对 2025，使用 C++20、x64 和 Windows SDK 10.0.22621.0。[Autodesk 工具链要求](https://help.autodesk.com/cloudhelp/2025/ENU/MAXDEV-Developer/files/about_the_3ds_max_sdk/sdk_requirements.html) · [C++ 版本对齐表](https://aps.autodesk.com/developer/overview/me-vfx-platform-alignment)

所有机器相关路径保存在 EXE 旁的 `build_and_deploy.ini`。

| 配置 | 含义 |
| --- | --- |
| `UE.ProjectPath` | `.uproject` 文件，或只含一个 `.uproject` 的工程目录 |
| `UE.EnginePath` | 该工程实际使用的引擎根目录，目录下应有 `Engine/` |
| `Max.InstallPath` | 含 `3dsmax.exe` 的安装目录 |
| `Max.SdkPath` | 含 `include/max.h` 和 `lib/x64/Release/` 的 SDK 根目录 |
| `Build.CMakePath` | `cmake` 命令名或其可执行文件路径 |
| `Build.CMakeGenerator` / `CMakeToolset` | Max 使用的 CMake 生成器和 MSVC 工具集 |
| `Build.WindowsSdkVersion` | Max 使用的 Windows SDK 版本 |
| `Build.WindowsSdkPath` / `Build.VisualStudioPath` | Max 使用的 Windows Kits 根目录与 VS 2022 实例；UE 的编译器由所选引擎的 UnrealBuildTool 决定 |
| `Build.MaxConfiguration` | `Release` 或 `RelWithDebInfo` |

INI 使用 UTF-8，路径带空格无需引号；相对路径以 INI 所在目录为基准，支持 `%环境变量%`。引擎目录显式配置，避免工程关联未注册或多个同版本引擎之间的歧义。

如果已经单独安装 Max SDK，程序会验证其版本和所需的头文件、链接库。也可以从 [Autodesk SDK 下载页](https://aps.autodesk.com/developer/overview/3ds-max-api) 获取安装包。

## 发布插件

双击 `WyVehicleAssetBridgeManager.exe`，选择左侧的「发布插件」。点击「发布 UE 插件」或「发布 Max 插件」，程序会检查目标应用、编译该端、核对产物并安装。「全部发布」同时编译所选两端，等编译全部成功后再部署。进度和错误显示在发布日志中，完整构建记录在各端的 `build/logs/`。

目标 Max 仍运行时，弹窗显示「发布Max插件需要先关闭Max进程」，提供「我已关闭」和「不发布」。请先在 Max 保存文件并手动退出；「我已关闭」会重新检查，仍有目标进程时留在弹窗。Manager 不自动操作 Max，也不在发布后打开 Max。

目标 UE 工程仍运行时，弹窗仅提供「我已手动关闭」和「不发布」。请先在 UE 中保存地图和资源并手动退出，再点击「我已手动关闭」。Manager 会重新检查进程；仍运行时留在弹窗，确认退出后才继续发布。Manager 不自动保存或关闭 UE，不发送键盘快捷键，也不在发布后重新打开 UE。

全部发布中拒绝一端仅跳过该端；编译后若应用又被打开，会在部署前重新询问。

每一端的已安装版本显示为源码 SHA-256 指纹的前 12 位。插件源码、构建配置或随包资源的相对路径和内容发生变化时，该端按钮变绿，左侧显示「源码与插件版本不一致」。此时「全部发布」右边会出现绿色的「增量发布」，点击后只编译并部署有差异的插件。把文件改回原样后，提示会自动消失。

首次安装或升级没有源码指纹的旧插件时，先用单端发布或「全部发布」建立基准。后续成功部署会更新已安装版本；仅编译只更新本地 `build/latest`。

## 使用命令

双击或无参数运行 EXE 打开图形界面。`check-env` 和 `publish` 在命令行运行，默认读取 EXE 旁边的 INI，`-Config` 可指定另一份配置。

以上手动关闭确认仅用于图形界面。命令行发布保持非交互行为：目标应用未关闭时返回错误；`-Check` 和 `-BuildOnly` 不要求关闭目标应用。

`check-env` 逐项列出环境配置页的七项路径、验证结果和失败原因，并核对望月工程与引擎版本。INI 已填写的路径只验证原值；未填写的 UE5、3ds Max 和构建依赖按本机环境自动查找，望月工程需要在 INI 中指定。检查为只读，七项全部通过返回 `0`，任一项失败或配置文件读取出错返回 `1`。

```bat
rem 检查本机环境
WyVehicleAssetBridgeManager.exe check-env

rem 检查另一份 INI 对应的环境
WyVehicleAssetBridgeManager.exe check-env -Config build_and_deploy.local.ini

rem 发布前检查构建参数、文件路径与部署目录
WyVehicleAssetBridgeManager.exe publish -Check

rem 默认同时编译两端，全部成功后部署
WyVehicleAssetBridgeManager.exe publish

rem 增量发布，有差异时编译并安装，两端都一致时直接成功退出
WyVehicleAssetBridgeManager.exe publish -ChangedOnly

rem 预览增量发布将处理的插件
WyVehicleAssetBridgeManager.exe publish -ChangedOnly -Check

rem 应用仍打开时，只编译两端
WyVehicleAssetBridgeManager.exe publish -BuildOnly

rem 单独验证某一端
WyVehicleAssetBridgeManager.exe publish -Target UE -BuildOnly
WyVehicleAssetBridgeManager.exe publish -Target Max -BuildOnly

rem 使用另一份配置（此文件名已被 Git 忽略）
WyVehicleAssetBridgeManager.exe publish -Config build_and_deploy.local.ini

rem 单独编译并发布某一端
WyVehicleAssetBridgeManager.exe publish -Target UE
WyVehicleAssetBridgeManager.exe publish -Target Max
```

在交互终端中，Windows 可能让窗口程序在后台继续运行。需要等待发布完成并取得退出码时，PowerShell 可用 `.\WyVehicleAssetBridgeManager.exe publish | Out-Host` 后读取 `$LASTEXITCODE`，CMD 可用 `start "" /b /wait WyVehicleAssetBridgeManager.exe publish` 后读取 `%ERRORLEVEL%`。

UE 调用配置引擎的 `RunUAT BuildPlugin`，构建 Win64 Development Editor；Max 通过 CMake 编译并打包。默认两项构建并行运行，各自写日志。任意一端失败，整体返回非零退出码，保留原来的 `latest/` 和已部署插件。两端均成功后才更新最新产物，再进行部署。

`-Check` 验证配置、必需路径和已有部署目录的归属。编译器、SDK ABI、写权限和 DLL 锁定在实际执行中验证。同一工作区一次只能运行一个发布或构建任务。

## 部署与加载

- UE：`UE.ProjectPath` 对应工程下的 `Plugins/WyVehicleAssetBridge/`。如果 `Plugins` 为目录联接，自动解析实际目录并显示目标路径。
- Max：`Max.InstallPath/ApplicationPlugins/WyVehicleAssetBridge/`。包内的 `.gup` 由 Max 2025 启动时加载。

部署前关闭所选目标对应的 UE 编辑器或 3ds Max。安装目录位于 Program Files 时，运行程序的账号需要对该目录具有写权限。部署完成后重新启动应用加载插件。

程序只替换自身插件目录。两端文件先复制到临时目录，再替换目标。发生替换错误时会尝试恢复先前版本，无法自动恢复时会输出备份位置。已有同名目录若没有本工具写入的管理标记，程序会停止，避免覆盖其他来源的插件。UE 插件默认启用，工程若显式禁用它，需要先启用。

从旧名称升级时，程序会识别同一位置由本工具管理的旧插件目录。构建成功后迁移本地最新产物，发布成功后迁移安装目录。

## 离线验证

```bat
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\build_pipeline.tests.ps1
powershell.exe -NoProfile -STA -ExecutionPolicy Bypass -File tests\environment_setup.tests.ps1
```

测试使用隔离的临时包和假编译器，覆盖路径配置、源码版本与按钮状态、增量发布、编译失败和部署回滚。

在望月工程运行 UE 自动化测试 `WyVehicleAssetBridge.VehiclePreview.Menu`，可检查蓝图编辑器的图表、类默认值两种工具栏、车型过滤和入口唯一性。普通测试不会切换车辆。单独启动测试编辑器并同时传入 `-unattended -WYPreviewIsolatedTest`，测试会执行 **打开载具预览器** 菜单，验证预览世界新增了当前蓝图 `BP_SportsCar106` 的临时实例，随后关闭预览页签。

在望月工程运行 UE 自动化测试 `WyVehicleAssetBridge.Headlights.SportsCar106`，可在临时车辆蓝图中创建前大灯和光晕，对照 `BP_SportsCar106` 检查默认参数和组件层级，并验证重复执行和单侧补建。

真实 UE 桥接回归需先编译 UE 插件（`publish -Target UE -BuildOnly`），再运行：

```bat
python tests\ue_bridge_integration.py
rem 可选：使用另一份环境配置
python tests\ue_bridge_integration.py --config build_and_deploy.local.ini
```

该测试读取 INI 中的引擎路径与工程配置，复制 `ue_plugins/build/latest` 插件到临时工程，以随机端口启动独立 UE 编辑器。验证部件与 LOD 隔离、顶点和三角形增删、逐面角的两个 UV 通道及法线、单独静态网格写入、原生撤销重做和碰撞生成；不写入配置的用户工程、不保存测试资产，结束时仅关闭自身启动的编辑器。日志、协议记录和 JSON 报告保留在 `ue_plugins/build/integration-tests/`。
