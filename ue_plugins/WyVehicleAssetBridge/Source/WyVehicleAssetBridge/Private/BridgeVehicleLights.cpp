#include "BridgeVehicleLights.h"
#include "BridgeHeadlightPlacement.h"
#include "BridgeVehicleBlueprint.h"

#include "Animation/Skeleton.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/SpotLightComponent.h"
#include "Engine/Blueprint.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "Engine/SCS_Node.h"
#include "Engine/SimpleConstructionScript.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/SkeletalMeshSocket.h"
#include "Engine/TextureLightProfile.h"
#include "GameFramework/Pawn.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "ScopedTransaction.h"
#include "UObject/Package.h"

namespace WyHeadlights
{
const FName HeadTag(TEXT("WY.Light.Head"));
const FName BodyBone(TEXT("Body"));
constexpr const TCHAR* ProfilePath = TEXT("/Game/Vehicle/CommonVH/IES/IES_SportCar.IES_SportCar");

struct FSide
{
    FName Variable;
    FName Socket;
    FName Bone;
    USCS_Node* Node = nullptr;
    USpotLightComponent* Light = nullptr;
    bool bAttach = false;
    bool bAddSocket = false;
    bool bPlace = false;

    bool NeedsTag() const { return Light && !Light->ComponentHasTag(HeadTag); }
    bool NeedsEdit() const { return !Light || bAttach || NeedsTag(); }
};

struct FPlan
{
    FSide Sides[2] = {
        { TEXT("HeadLight_L"), TEXT("fx_HeadL"), TEXT("D_Headlight_L") },
        { TEXT("HeadLight_R"), TEXT("fx_HeadR"), TEXT("D_Headlight_R") }
    };
    USkeletalMeshComponent* Body = nullptr;
    USkeletalMesh* Mesh = nullptr;
    USkeleton* Skeleton = nullptr;

    bool NeedsPlacement() const { return Sides[0].bPlace || Sides[1].bPlace; }
    bool NeedsProfile() const { return !Sides[0].Light || !Sides[1].Light; }

    bool Read(UBlueprint* BP, FText& Reason);
};

bool FPlan::Read(UBlueprint* BP, FText& Reason)
{
    Reason = FText::GetEmpty();
    auto* Class = BP ? Cast<UBlueprintGeneratedClass>(BP->GeneratedClass) : nullptr;
    if (!Class || !WyIsVehicleBlueprint(BP) || !BP->SimpleConstructionScript || BP->Status == BS_Error)
    {
        Reason = INVTEXT("请先检查车辆蓝图并修复编译错误。");
        return false;
    }
    APawn* CDO = Class->GetDefaultObject<APawn>();
    Body = CDO ? Cast<USkeletalMeshComponent>(CDO->GetDefaultSubobjectByName(TEXT("Mesh Component"))) : nullptr;
    Mesh = Body ? Body->GetSkeletalMeshAsset() : nullptr;
    Skeleton = Mesh ? Mesh->GetSkeleton() : nullptr;
    if (!Skeleton)
    {
        Reason = INVTEXT("车辆的 Mesh Component 缺少车身网格或骨架。");
        return false;
    }

    // Recognize renamed lights by their mount. Never edit a parent Blueprint from a child.
    auto Inspect = [&](UActorComponent* Component, FName Name, FName Mount, bool bOnBody, USCS_Node* LocalNode)
    {
        USpotLightComponent* Spot = Cast<USpotLightComponent>(Component);
        for (FSide& Side : Sides)
        {
            if (Name != Side.Variable && !(Spot && bOnBody && Mount == Side.Socket))
                continue;
            if (!Spot || Side.Light || !bOnBody || (!Mount.IsNone() && Mount != Side.Socket && Mount != Side.Bone))
            {
                Reason = FText::Format(INVTEXT("请检查 {0} 的名称、类型、父节点或重复挂接。"), FText::FromName(Name));
                return false;
            }
            Side.Node = LocalNode;
            Side.Light = Spot;
            Side.bAttach = Mount != Side.Socket;
            if (Side.NeedsEdit() && !LocalNode)
            {
                Reason = FText::Format(INVTEXT("请在父蓝图中补齐 {0} 的挂点或标签。"), FText::FromName(Name));
                return false;
            }
            return true;
        }
        if (Spot && Spot->ComponentHasTag(HeadTag))
        {
            Reason = FText::Format(INVTEXT("已有头灯 {0}，请先确认左右命名或挂点，避免重复创建。"), FText::FromName(Name));
            return false;
        }
        return true;
    };

    for (UActorComponent* Component : CDO->GetComponents())
    {
        auto* Scene = Cast<USceneComponent>(Component);
        if (Component && !Inspect(Component, Component->GetFName(), Scene ? Scene->GetAttachSocketName() : NAME_None,
                                  Scene && Scene->GetAttachParent() == Body, nullptr))
            return false;
    }
    TArray<UBlueprintGeneratedClass*> Hierarchy;
    UBlueprint::GetBlueprintHierarchyFromClass(Class, Hierarchy);
    for (const UBlueprintGeneratedClass* Level : Hierarchy)
    {
        USimpleConstructionScript* SCS = Level->SimpleConstructionScript;
        if (!SCS)
            continue;
        for (USCS_Node* Node : SCS->GetAllNodes())
        {
            if (!Node)
                continue;
            const bool bOnBody = SCS->GetRootNodes().Contains(Node) &&
                (Node->GetParentComponentTemplate(Class) == Body ||
                 (Node->ParentComponentOrVariableName.IsNone() && CDO->GetRootComponent() == Body));
            if (!Inspect(Node->GetActualComponentTemplate(Class), Node->GetVariableName(), Node->AttachToName,
                         bOnBody, SCS == BP->SimpleConstructionScript ? Node : nullptr))
                return false;
        }
    }

    bool bChanged = false;
    const FReferenceSkeleton& Ref = Mesh->GetRefSkeleton();
    for (FSide& Side : Sides)
    {
        if (!Side.Light && BP->SimpleConstructionScript->GenerateNewComponentName(USpotLightComponent::StaticClass(), Side.Variable) != Side.Variable)
        {
            Reason = FText::Format(INVTEXT("名称 {0} 已被占用，请检查蓝图变量。"), FText::FromName(Side.Variable));
            return false;
        }
        // UE resolves mesh sockets before skeleton sockets. Keep the effective one untouched.
        const USkeletalMeshSocket* Existing = Mesh->FindSocket(Side.Socket);
        Side.bAddSocket = Existing == nullptr;
        Side.bPlace = Side.bAddSocket && Ref.FindBoneIndex(Side.Bone) == INDEX_NONE;
        const FName Parent = Existing ? Existing->BoneName : (Side.bPlace ? BodyBone : Side.Bone);
        if (Ref.FindBoneIndex(Parent) == INDEX_NONE || (Side.bAddSocket && Ref.FindBoneIndex(Side.Socket) != INDEX_NONE))
        {
            Reason = FText::Format(INVTEXT("无法创建或使用 {0}，请检查父骨骼 {1} 或同名骨骼。"),
                FText::FromName(Side.Socket), FText::FromName(Parent));
            return false;
        }
        bChanged |= Side.bAddSocket || Side.NeedsEdit();
    }
    if (!bChanged)
        Reason = INVTEXT("左右前大灯、挂点和控制标签已配置。");
    else if (NeedsPlacement())
        Reason = INVTEXT("缺少专用头灯骨骼，将预览并确认车身上的灯位。");
    return bChanged;
}

void SetDefaults(USpotLightComponent* Light, UTextureLightProfile* Profile)
{
    // Saved SportsCar106 settings. Lighting caches this peak at runtime and fades it by tag.
    Light->SetMobility(EComponentMobility::Movable);
    Light->SetRelativeTransform(FTransform::Identity);
    Light->SetUseInverseSquaredFalloff(true);
    Light->SetIntensityUnits(ELightUnits::Lumens);
    Light->SetIntensity(32.f);
    Light->SetLightFColor(FColor(208, 231, 255));
    Light->SetAttenuationRadius(1500.f);
    Light->SetInnerConeAngle(15.f);
    Light->SetOuterConeAngle(35.f);
    Light->SetCastShadows(true);
    Light->SetIndirectLightingIntensity(1.f);
    Light->SetVolumetricScatteringIntensity(.25f);
    Light->SetIESTexture(Profile);
    Light->SetUseIESBrightness(false);
    Light->SetIESBrightnessScale(1.f);
    Light->ComponentTags.AddUnique(HeadTag);
}

// An estimated offset belongs to this body shape. Do not leak it to another mesh on the same rig.
bool HasSharedSkeleton(const FPlan& Plan)
{
    IAssetRegistry& Registry = FAssetRegistryModule::GetRegistry();
    TArray<FName> Referencers;
    if (Registry.IsLoadingAssets() || !Registry.GetReferencers(Plan.Skeleton->GetPackage()->GetFName(), Referencers))
        return true;
    for (const FName Package : Referencers)
    {
        if (Package == Plan.Mesh->GetPackage()->GetFName())
            continue;
        TArray<FAssetData> Assets;
        Registry.GetAssetsByPackageName(Package, Assets);
        for (const FAssetData& Asset : Assets)
            if (Asset.AssetClassPath == USkeletalMesh::StaticClass()->GetClassPathName())
                return true;
    }
    return false;
}

bool Apply(UBlueprint* BP, const FPlan& Plan, const FVector (&Positions)[2], UTextureLightProfile* Profile, FText& Message)
{
    const bool bLocalPlacement = Plan.NeedsPlacement() && HasSharedSkeleton(Plan);
    USimpleConstructionScript* SCS = BP->SimpleConstructionScript;
    const bool bWasDirty = BP->GetPackage()->IsDirty();
    FScopedTransaction Transaction(INVTEXT("创建载具前大灯"));
    USCS_Node* NewNodes[2]{};

    // Stage both templates before touching any existing node, socket or asset.
    for (int32 I = 0; I < 2; ++I)
    {
        const FSide& Side = Plan.Sides[I];
        if (Side.Light)
            continue;
        USCS_Node* Node = NewNodes[I] = SCS->CreateNode(USpotLightComponent::StaticClass(), Side.Variable);
        auto* Spot = Node ? Cast<USpotLightComponent>(Node->ComponentTemplate) : nullptr;
        if (!Spot || Node->GetVariableName() != Side.Variable)
        {
            for (USCS_Node* Staged : NewNodes)
                if (Staged && Staged->ComponentTemplate)
                    Staged->ComponentTemplate->Rename(nullptr, GetTransientPackage(),
                        REN_DontCreateRedirectors | REN_NonTransactional | REN_DoNotDirty);
            Transaction.Cancel();
            BP->GetPackage()->SetDirtyFlag(bWasDirty);
            Message = FText::Format(INVTEXT("无法创建组件 {0}，已取消本次操作。"), FText::FromName(Side.Variable));
            return false;
        }
        SetDefaults(Spot, Profile);
    }

    const bool bChangeBP = Plan.Sides[0].NeedsEdit() || Plan.Sides[1].NeedsEdit();
    if (bChangeBP)
        BP->Modify();
    TArray<FString> Changed;
    if (bChangeBP)
        Changed.Add(BP->GetName());
    for (int32 I = 0; I < 2; ++I)
    {
        const FSide& Side = Plan.Sides[I];
        if (Side.bAddSocket)
        {
            const FName Parent = Side.bPlace ? BodyBone : Side.Bone;
            const bool bMeshOnly = (Side.bPlace && bLocalPlacement) ||
                Plan.Skeleton->GetReferenceSkeleton().FindBoneIndex(Parent) == INDEX_NONE;
            UObject* Owner = bMeshOnly ? static_cast<UObject*>(Plan.Mesh) : static_cast<UObject*>(Plan.Skeleton);
            Owner->Modify();
            auto* Socket = NewObject<USkeletalMeshSocket>(Owner, NAME_None, RF_Transactional);
            Socket->SocketName = Side.Socket;
            Socket->BoneName = Parent;
            if (Side.bPlace)
            {
                const FReferenceSkeleton& Ref = Plan.Mesh->GetRefSkeleton();
                const FTransform Bone = Ref.GetBoneAbsoluteTransform(Ref.FindBoneIndex(Parent));
                Socket->RelativeLocation = Bone.InverseTransformPosition(Positions[I]);
                Socket->RelativeRotation = Bone.GetRotation().Inverse().Rotator();
            }
            // AddSocket(..., true) creates a second copy on the mesh. Write exactly one owner.
            if (bMeshOnly)
                Plan.Mesh->GetMeshOnlySocketList().Add(Socket);
            else
                Plan.Skeleton->Sockets.Add(Socket);
            Changed.AddUnique(Owner->GetName());
        }
        if (USCS_Node* Node = NewNodes[I])
        {
            Node->SetParent(Plan.Body);
            Node->AttachToName = Side.Socket;
            SCS->AddNode(Node);
        }
        else
        {
            if (Side.bAttach)
            {
                Side.Node->Modify();
                Side.Node->SetParent(Plan.Body);
                Side.Node->AttachToName = Side.Socket;
            }
            if (Side.NeedsTag())
            {
                Side.Light->Modify();
                Side.Light->ComponentTags.AddUnique(HeadTag);
            }
        }
    }
    if (bChangeBP)
        FBlueprintEditorUtils::MarkBlueprintAsStructurallyModified(BP);
    else
        BP->BroadcastChanged();
    Message = FText::Format(INVTEXT("已补齐左右前大灯。请手动保存 {0}。"), FText::FromString(FString::Join(Changed, TEXT("、"))));
    return true;
}
}

bool WyCanCreateHeadlights(UBlueprint* Blueprint, FText& Reason)
{
    return WyHeadlights::FPlan().Read(Blueprint, Reason);
}

bool WyCreateHeadlights(UBlueprint* Blueprint, FText& Message)
{
    using namespace WyHeadlights;
    FPlan Plan;
    if (!Plan.Read(Blueprint, Message))
        return false;
    FVector Positions[2]{FVector::ZeroVector, FVector::ZeroVector};
    if (Plan.NeedsPlacement())
    {
        if (Plan.Mesh->IsCompiling())
        {
            Message = INVTEXT("车身网格正在编译，请稍后再试。");
            return false;
        }
        const bool bEstimated = WyEstimateHeadlights(Plan.Body, Positions[0], Positions[1]);
        if (!WyConfirmHeadlights(Plan.Body, bEstimated, Plan.Sides[0].bPlace ? &Positions[0] : nullptr,
                                 Plan.Sides[1].bPlace ? &Positions[1] : nullptr))
        {
            Message = FText::GetEmpty();
            return false;
        }
        // A modal Slate loop can rebuild the Blueprint or release its old CDO.
        FPlan Current;
        if (!Current.Read(Blueprint, Message))
            return false;
        if (Current.Mesh != Plan.Mesh || Current.Sides[0].bPlace != Plan.Sides[0].bPlace ||
            Current.Sides[1].bPlace != Plan.Sides[1].bPlace)
        {
            Message = INVTEXT("车身或挂点已变化，请重新确认位置。");
            return false;
        }
        Plan = Current;
    }
    UTextureLightProfile* Profile = Plan.NeedsProfile() ? LoadObject<UTextureLightProfile>(nullptr, ProfilePath) : nullptr;
    if (Plan.NeedsProfile() && !Profile)
    {
        Message = INVTEXT("无法加载 /Game/Vehicle/CommonVH/IES/IES_SportCar，未修改蓝图和挂点。");
        return false;
    }
    return Apply(Blueprint, Plan, Positions, Profile, Message);
}
