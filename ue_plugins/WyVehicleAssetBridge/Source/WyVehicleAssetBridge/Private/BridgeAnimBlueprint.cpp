#include "BridgeAnimBlueprint.h"
#include "BridgeWheelBindings.h"

#include "Animation/AnimBlueprint.h"
#include "Animation/AnimBlueprintGeneratedClass.h"
#include "Animation/AnimInstance.h"
#include "Animation/Skeleton.h"
#include "AnimationGraphSchema.h"
#include "AnimGraphNode_ComponentToLocalSpace.h"
#include "AnimGraphNode_MeshRefPose.h"
#include "AnimGraphNode_ModifyBone.h"
#include "AnimGraphNode_Root.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphPin.h"
#include "Engine/SkeletalMesh.h"
#include "Factories/AnimBlueprintFactory.h"
#include "K2Node_GetArrayItem.h"
#include "K2Node_VariableGet.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Kismet2/CompilerResultsLog.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Logging/TokenizedMessage.h"
#include "UObject/UnrealType.h"

namespace
{
UClass* FGearAnimParent()
{
    return LoadClass<UAnimInstance>(nullptr, TEXT("/Script/FGearPlugin.FGearAnimInstance"), nullptr, LOAD_NoWarn);
}

template <class T>
T* AddNode(UEdGraph* Graph, int32 X, int32 Y)
{
    FGraphNodeCreator<T> Creator(*Graph);
    T* Node = Creator.CreateNode(false);
    Node->NodePosX = X;
    Node->NodePosY = Y;
    Creator.Finalize();
    return Node;
}

UEdGraphPin* SplitField(const UEdGraphSchema_K2* Schema, UEdGraphPin* Parent, const TCHAR* Field)
{
    if (!Parent)
        return nullptr;
    if (Parent->SubPins.IsEmpty() && Schema->CanSplitStructPin(*Parent))
        Schema->SplitPin(Parent, false);
    const FName Name(*FString::Printf(TEXT("%s_%s"), *Parent->PinName.ToString(), Field));
    for (UEdGraphPin* Child : Parent->SubPins)
        if (Child->PinName == Name)
            return Child;
    return nullptr;
}

UEdGraphPin* PoseOutput(UEdGraphNode* Node)
{
    for (UEdGraphPin* Pin : Node->Pins)
        if (Pin && Pin->Direction == EGPD_Output && UAnimationGraphSchema::IsPosePin(Pin->PinType))
            return Pin;
    return nullptr;
}

bool Connect(const UEdGraphSchema_K2* Schema, UEdGraphPin* From, UEdGraphPin* To)
{
    return From && To && Schema->TryCreateConnection(From, To);
}

UAnimGraphNode_ModifyBone* AddWheelControl(UEdGraph* Graph, FName Bone, bool bTranslation, int32 Row)
{
    FGraphNodeCreator<UAnimGraphNode_ModifyBone> Creator(*Graph);
    auto* Control = Creator.CreateNode(false);
    Control->NodePosX = bTranslation ? -420 : -80;
    Control->NodePosY = Row * 270;
    Control->Node.BoneToModify.BoneName = Bone;
    Control->Node.TranslationMode = bTranslation ? BMM_Additive : BMM_Ignore;
    Control->Node.RotationMode = bTranslation ? BMM_Ignore : BMM_Additive;
    Control->Node.TranslationSpace = Control->Node.RotationSpace = BCS_ComponentSpace;
    Control->Node.ScaleMode = BMM_Ignore;
    Creator.Finalize();
    const FName InactiveChannel = bTranslation ? TEXT("Rotation") : TEXT("Translation");
    for (int32 Index = 0; Index < Control->ShowPinForProperties.Num(); ++Index)
    {
        const FName Property = Control->ShowPinForProperties[Index].PropertyName;
        if (Property == InactiveChannel || Property == TEXT("Scale"))
            Control->SetPinVisibility(false, Index);
    }
    return Control;
}

bool MakeWheelGraph(UAnimBlueprint* Blueprint, const FReferenceSkeleton& Reference, FString& Error)
{
    UEdGraph* Graph = nullptr;
    UAnimGraphNode_Root* Root = nullptr;
    for (UEdGraph* Candidate : Blueprint->FunctionGraphs)
    {
        if (Candidate->GetFName() == UEdGraphSchema_K2::GN_AnimGraph)
        {
            TArray<UAnimGraphNode_Root*> Roots;
            Candidate->GetNodesOfClass(Roots);
            if (Roots.Num() == 1)
            {
                Graph = Candidate;
                Root = Roots[0];
            }
            break;
        }
    }
    if (!Root)
    {
        Error = TEXT("动画蓝图缺少默认 AnimGraph 输出节点。");
        return false;
    }
    const auto* Schema = CastChecked<UAnimationGraphSchema>(Graph->GetSchema());
    FGraphNodeCreator<UK2Node_VariableGet> AxlesCreator(*Graph);
    auto* Axles = AxlesCreator.CreateNode(false);
    Axles->VariableReference.SetSelfMember(TEXT("axles"));
    Axles->NodePosX = -1230;
    Axles->NodePosY = 490;
    AxlesCreator.Finalize();

    // FGear supplies suspension offsets in cm and wheel rotations in vehicle axes.
    TArray<UAnimGraphNode_ModifyBone*> Controls;
    for (int32 Axle = 0; Axle < 2; ++Axle)
    {
        auto* Get = AddNode<UK2Node_GetArrayItem>(Graph, -860, 160 + Axle * 540);
        if (!Connect(Schema, Axles->FindPin(TEXT("axles"), EGPD_Output), Get->GetTargetArrayPin()))
        {
            Error = TEXT("无法连入 FGear 动画实例的 Axles 数组。");
            return false;
        }
        Schema->TrySetDefaultValue(*Get->GetIndexPin(), FString::FromInt(Axle));
        for (int32 Side = 0; Side < 2; ++Side)
        {
            const int32 Index = Axle * 2 + Side;
            UEdGraphPin* Wheel = SplitField(Schema, Get->GetResultPin(), Side == 0 ? TEXT("left") : TEXT("right"));
            UEdGraphPin* Position = SplitField(Schema, Wheel, TEXT("position"));
            UEdGraphPin* Rotation = SplitField(Schema, Wheel, TEXT("rotation"));
            const auto& Binding = WyVehicleWheels[Index];
            auto* Brake = AddWheelControl(Graph, Binding.BrakeBone, true, Index);
            auto* WheelRotation = AddWheelControl(Graph, Binding.WheelBone, false, Index);
            if (!Connect(Schema, Position, Brake->FindPin(TEXT("Translation"), EGPD_Input)) ||
                !Connect(Schema, Rotation, WheelRotation->FindPin(TEXT("Rotation"), EGPD_Input)))
            {
                Error = FString::Printf(TEXT("无法连接刹车骨骼 %s 的位置或车轮骨骼 %s 的旋转。"),
                                        Binding.BrakeBone, Binding.WheelBone);
                return false;
            }
            Controls.Add(Brake);
            Controls.Add(WheelRotation);
        }
    }

    // UE reference skeleton indices put parents before their children. Apply a parent's
    // control first so its children evaluate against the already-modified pose.
    Controls.Sort([&Reference](const UAnimGraphNode_ModifyBone& A, const UAnimGraphNode_ModifyBone& B)
    {
        return Reference.FindBoneIndex(A.Node.BoneToModify.BoneName) < Reference.FindBoneIndex(B.Node.BoneToModify.BoneName);
    });
    auto* RefPose = AddNode<UAnimGraphNode_MeshRefPose>(Graph, -860, -180);
    UEdGraphPin* Pose = PoseOutput(RefPose);
    for (auto* Control : Controls)
    {
        if (!Connect(Schema, Pose, Control->FindPin(TEXT("ComponentPose"), EGPD_Input)))
        {
            Error = TEXT("无法串接刹车与车轮骨骼的组件空间姿势。");
            return false;
        }
        Pose = PoseOutput(Control);
    }
    auto* Local = AddNode<UAnimGraphNode_ComponentToLocalSpace>(Graph, 310, 840);
    Root->NodePosX = 630;
    Root->NodePosY = 840;
    if (!Connect(Schema, Pose, Local->FindPin(TEXT("ComponentPose"), EGPD_Input)) ||
        !Connect(Schema, PoseOutput(Local), Root->FindPin(TEXT("Result"), EGPD_Input)))
    {
        Error = TEXT("无法将车轮姿势连接到动画蓝图输出。");
        return false;
    }
    return true;
}
}

bool WyValidateAnimBlueprintDependencies(FString& Error)
{
    UClass* Parent = FGearAnimParent();
    const auto* Axles = Parent ? FindFProperty<FArrayProperty>(Parent, TEXT("axles")) : nullptr;
    const auto* Axle = Axles ? CastField<FStructProperty>(Axles->Inner) : nullptr;
    for (const TCHAR* Side : {TEXT("left"), TEXT("right")})
    {
        const auto* Wheel = Axle ? FindFProperty<FStructProperty>(Axle->Struct, Side) : nullptr;
        const auto* Position = Wheel ? FindFProperty<FStructProperty>(Wheel->Struct, TEXT("position")) : nullptr;
        const auto* Rotation = Wheel ? FindFProperty<FStructProperty>(Wheel->Struct, TEXT("rotation")) : nullptr;
        if (!Position || Position->Struct != TBaseStructure<FVector>::Get() ||
            !Rotation || Rotation->Struct != TBaseStructure<FRotator>::Get())
        {
            Error = TEXT("请确认当前工程已启用 FGearPlugin，且 FGearAnimInstance 的 Axles 含有左右轮位置与旋转。");
            return false;
        }
    }
    return true;
}

bool WyCreateAnimBlueprint(UObject* Outer, FName Name, USkeleton* Skeleton, USkeletalMesh* PreviewMesh,
                           UAnimBlueprint*& OutBlueprint, FString& Error)
{
    OutBlueprint = nullptr;
    if (!WyValidateAnimBlueprintDependencies(Error))
        return false;
    if (!Skeleton || !PreviewMesh)
    {
        Error = TEXT("创建动画蓝图需要车辆骨骼和骨骼网格体。");
        return false;
    }
    auto* Factory = NewObject<UAnimBlueprintFactory>();
    Factory->ParentClass = FGearAnimParent();
    Factory->TargetSkeleton = Skeleton;
    Factory->PreviewSkeletalMesh = PreviewMesh;
    OutBlueprint = Cast<UAnimBlueprint>(Factory->FactoryCreateNew(UAnimBlueprint::StaticClass(), Outer, Name,
        RF_Public | RF_Standalone | RF_Transactional, nullptr, GWarn));
    if (!OutBlueprint)
    {
        Error = TEXT("UE 未能创建 FGear 动画蓝图。");
        return false;
    }
    if (!MakeWheelGraph(OutBlueprint, PreviewMesh->GetRefSkeleton(), Error))
        return false;
    FBlueprintEditorUtils::MarkBlueprintAsModified(OutBlueprint);
    FCompilerResultsLog Log;
    FKismetEditorUtilities::CompileBlueprint(OutBlueprint,
        EBlueprintCompileOptions::SkipGarbageCollection | EBlueprintCompileOptions::SkipSave, &Log);
    if (Log.NumErrors || OutBlueprint->Status == BS_Error || !Cast<UAnimBlueprintGeneratedClass>(OutBlueprint->GeneratedClass))
    {
        Error = TEXT("车轮动画蓝图编译失败。");
        for (const auto& Message : Log.Messages)
            if (Message->GetSeverity() == EMessageSeverity::Error)
                Error += TEXT(" ") + Message->ToText().ToString();
        return false;
    }
    return true;
}
