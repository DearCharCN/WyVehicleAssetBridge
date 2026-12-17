#include "BridgeVehicleLights.h"
#include "BridgeHeadlightPlacement.h"
#include "BridgeVehicleBlueprint.h"

#include "Animation/Skeleton.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "Components/MaterialBillboardComponent.h"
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
#include "Materials/MaterialInterface.h"
#include "ScopedTransaction.h"
#include "UObject/Package.h"

namespace WyHeadlights
{
const FName HeadTag(TEXT("WY.Light.Head"));
const FName BodyBone(TEXT("Body"));
constexpr const TCHAR* ProfilePath = TEXT("/Game/Vehicle/CommonVH/IES/IES_CarLight_01.IES_CarLight_01");
constexpr const TCHAR* FlarePath = TEXT("/Game/Vehicle/CommonVH/MaterialInstance/MI_HeadLightFlare.MI_HeadLightFlare");

struct FSide
{
    FName Variable;
    FName Socket;
    FName Bone;
    FName FlareName;
    float Radius;
    float Specular;
    double FlareY;
    USCS_Node* Node = nullptr;
    USpotLightComponent* Light = nullptr;
    bool bHasFlare = false;
    bool bAttach = false;
    bool bAddSocket = false;
    bool bPlace = false;

    bool NeedsTag() const { return Light && !Light->ComponentHasTag(HeadTag); }
    bool NeedsLightEdit() const { return !Light || bAttach || NeedsTag(); }
    bool NeedsEdit() const { return NeedsLightEdit() || !bHasFlare; }
};

struct FPlan
{
    // BP_SportsCar106 uses different attenuation and specular settings on each side.
    FSide Sides[2] = {
        { TEXT("HeadLight_L"), TEXT("fx_HeadL"), TEXT("D_Headlight_L"), TEXT("Flare_L"), 1000.f, .03f, -0.744906939 },
        { TEXT("HeadLight_R"), TEXT("fx_HeadR"), TEXT("D_Headlight_R"), TEXT("Flare_R"),  500.f, .05f,  0.744906939 }
    };
    USkeletalMeshComponent* Body = nullptr;
    USkeletalMesh* Mesh = nullptr;
    USkeleton* Skeleton = nullptr;

    bool NeedsPlacement() const { return Sides[0].bPlace || Sides[1].bPlace; }
    bool NeedsProfile() const { return !Sides[0].Light || !Sides[1].Light; }
    bool NeedsFlareMaterial() const { return !Sides[0].bHasFlare || !Sides[1].bHasFlare; }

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

    // A child may precede its parent in the SCS or inherit it from another Blueprint.
    struct FBillboard
    {
        FName Name;
        UMaterialBillboardComponent* Component;
        USceneComponent* Parent;
    };
    TArray<FBillboard> Billboards;
    auto Inspect = [&](UActorComponent* Component, FName Name, FName Mount, bool bOnBody, USCS_Node* Node)
    {
        if (auto* Billboard = Cast<UMaterialBillboardComponent>(Component))
        {
            USceneComponent* Parent = Billboard->GetAttachParent();
            if (Node)
            {
                USCS_Node* ParentNode = Node->GetSCS()->FindParentNode(Node);
                Parent = ParentNode ? Cast<USceneComponent>(ParentNode->GetActualComponentTemplate(Class))
                                    : Node->GetParentComponentTemplate(Class);
            }
            Billboards.Add({Name, Billboard, Parent});
        }

        // Recognize renamed lights by their mount. Never edit a parent Blueprint from a child.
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
            Side.Node = Node;
            Side.Light = Spot;
            Side.bAttach = Mount != Side.Socket;
            if (Side.NeedsLightEdit() && (!Node || Node->GetSCS() != BP->SimpleConstructionScript))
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
            if (!Inspect(Node->GetActualComponentTemplate(Class), Node->GetVariableName(), Node->AttachToName, bOnBody, Node))
                return false;
        }
    }

    bool bChanged = false;
    const FReferenceSkeleton& Ref = Mesh->GetRefSkeleton();
    for (FSide& Side : Sides)
    {
        for (const FBillboard& Billboard : Billboards)
        {
            const bool bOnLight = Side.Light && Billboard.Parent == Side.Light;
            if (Billboard.Name != Side.FlareName &&
                !(bOnLight && Billboard.Component->Elements.ContainsByPredicate([](const FMaterialSpriteElement& Element)
                {
                    return Element.Material && Element.Material->GetPathName() == FlarePath;
                })))
                continue;
            if (!bOnLight || Side.bHasFlare)
            {
                Reason = FText::Format(INVTEXT("请检查 {0} 的父灯或重复挂接。"), FText::FromName(Billboard.Name));
                return false;
            }
            Side.bHasFlare = true;
        }
        if (!Side.bHasFlare && BP->SimpleConstructionScript->GenerateNewComponentName(
                UMaterialBillboardComponent::StaticClass(), Side.FlareName) != Side.FlareName)
        {
            Reason = FText::Format(INVTEXT("名称 {0} 已被占用，请检查蓝图变量或组件类型。"), FText::FromName(Side.FlareName));
            return false;
        }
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
        Reason = INVTEXT("左右前大灯、光晕、挂点和控制标签已配置。");
    else if (NeedsPlacement())
        Reason = INVTEXT("缺少专用头灯骨骼，将预览并确认车身上的灯位。");
    return bChanged;
}

void SetDefaults(USpotLightComponent* Light, const FSide& Side, UTextureLightProfile* Profile)
{
    // Saved SportsCar106 settings. Lighting caches this peak at runtime and fades it by tag.
    Light->SetMobility(EComponentMobility::Movable);
    Light->SetRelativeLocationAndRotation(FVector(4.732262, 0., 0.485701568), FRotator(-3., 0., 0.));
    Light->SetUseInverseSquaredFalloff(true);
    Light->SetIntensityUnits(ELightUnits::Lumens);
    Light->SetIntensity(30.f);
    Light->SetLightFColor(FColor(243, 247, 255));
    Light->SetAttenuationRadius(Side.Radius);
    Light->SetSpecularScale(Side.Specular);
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

void SetFlareDefaults(UMaterialBillboardComponent* Flare, const FSide& Side, UMaterialInterface* Material)
{
    // Relative to the spot light, not the mesh socket. Both sizes are in world units.
    Flare->SetMobility(EComponentMobility::Movable);
    Flare->SetRelativeLocationAndRotation(FVector(-3.778501041, Side.FlareY, -0.457967289), FRotator(-90., 0., 0.));
    Flare->AddElement(Material, nullptr, false, 20.f, 300.f, nullptr);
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

bool Apply(UBlueprint* BP, const FPlan& Plan, const FVector (&Positions)[2], UTextureLightProfile* Profile,
           UMaterialInterface* FlareMaterial, FText& Message)
{
    const bool bLocalPlacement = Plan.NeedsPlacement() && HasSharedSkeleton(Plan);
    USimpleConstructionScript* SCS = BP->SimpleConstructionScript;
    const bool bWasDirty = BP->GetPackage()->IsDirty();
    FScopedTransaction Transaction(INVTEXT("创建载具前大灯和光晕"));
    USCS_Node* NewLights[2]{};
    USCS_Node* NewFlares[2]{};

    // Prepare every missing template before attaching anything or writing sockets.
    TArray<USCS_Node*, TInlineAllocator<4>> Staged;
    auto Stage = [&](UClass* Type, FName Name) -> USCS_Node*
    {
        USCS_Node* Node = SCS->CreateNode(Type, Name);
        if (Node && Node->ComponentTemplate)
        {
            Staged.Add(Node);
            if (Node->GetVariableName() == Name && Node->ComponentTemplate->IsA(Type))
                return Node;
        }
        for (USCS_Node* Pending : Staged)
            Pending->ComponentTemplate->Rename(nullptr, GetTransientPackage(),
                REN_DontCreateRedirectors | REN_NonTransactional | REN_DoNotDirty);
        Transaction.Cancel();
        BP->GetPackage()->SetDirtyFlag(bWasDirty);
        Message = FText::Format(INVTEXT("无法创建组件 {0}，已取消本次操作。"), FText::FromName(Name));
        return nullptr;
    };
    for (int32 I = 0; I < 2; ++I)
    {
        const FSide& Side = Plan.Sides[I];
        if (!Side.Light)
        {
            NewLights[I] = Stage(USpotLightComponent::StaticClass(), Side.Variable);
            if (!NewLights[I])
                return false;
            SetDefaults(CastChecked<USpotLightComponent>(NewLights[I]->ComponentTemplate), Side, Profile);
        }
        if (!Side.bHasFlare)
        {
            NewFlares[I] = Stage(UMaterialBillboardComponent::StaticClass(), Side.FlareName);
            if (!NewFlares[I])
                return false;
            SetFlareDefaults(CastChecked<UMaterialBillboardComponent>(NewFlares[I]->ComponentTemplate), Side, FlareMaterial);
        }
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
        if (USCS_Node* Node = NewLights[I])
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
        if (USCS_Node* Flare = NewFlares[I])
        {
            USCS_Node* Parent = NewLights[I] ? NewLights[I] : Side.Node;
            if (Parent && Parent->GetSCS() == SCS)
                Parent->AddChildNode(Flare);
            else
            {
                // Inherited and native parents are referenced by a root node in this SCS.
                if (Parent)
                    Flare->SetParent(Parent);
                else
                    Flare->SetParent(Side.Light);
                SCS->AddNode(Flare);
            }
        }
    }
    if (bChangeBP)
        FBlueprintEditorUtils::MarkBlueprintAsStructurallyModified(BP);
    else
        BP->BroadcastChanged();
    Message = FText::Format(INVTEXT("已补齐左右前大灯和光晕。请手动保存 {0}。"), FText::FromString(FString::Join(Changed, TEXT("、"))));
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
    UMaterialInterface* FlareMaterial = Plan.NeedsFlareMaterial() ? LoadObject<UMaterialInterface>(nullptr, FlarePath) : nullptr;
    if ((Plan.NeedsProfile() && !Profile) || (Plan.NeedsFlareMaterial() && !FlareMaterial))
    {
        const TCHAR* Missing = Plan.NeedsProfile() && !Profile ? ProfilePath : FlarePath;
        Message = FText::Format(INVTEXT("无法加载 {0}，未修改蓝图和挂点。"), FText::FromString(Missing));
        return false;
    }
    return Apply(Blueprint, Plan, Positions, Profile, FlareMaterial, Message);
}
