#include "BridgeHeadlightPlacement.h"

#include "Components/SkeletalMeshComponent.h"
#include "Engine/SkeletalMesh.h"
#include "Framework/Application/SlateApplication.h"
#include "Materials/MaterialInterface.h"
#include "Rendering/DrawElements.h"
#include "Rendering/SkeletalMeshRenderData.h"
#include "Styling/AppStyle.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SNumericEntryBox.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SLeafWidget.h"
#include "Widgets/SWindow.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "WyHeadlightPlacement"

namespace
{
const FSkeletalMeshLODRenderData* HeadlightLOD(const USkeletalMesh* Mesh)
{
    const auto* Data = Mesh && !Mesh->IsCompiling() ? Mesh->GetResourceForRendering() : nullptr;
    if (!Data || Data->LODRenderData.IsEmpty())
        return nullptr;
    const auto& LOD = Data->LODRenderData[0];
    return LOD.StaticVertexBuffers.PositionVertexBuffer.GetVertexData() ? &LOD : nullptr;
}

bool IsLightSlot(USkeletalMeshComponent* Body, const USkeletalMesh* Mesh, int32 Slot)
{
    if (!Mesh->GetMaterials().IsValidIndex(Slot))
        return false;
    const auto& Material = Mesh->GetMaterials()[Slot];
    const auto Matches = [](const FString& Name)
    {
        return Name.EndsWith(TEXT("_Light")) || Name.Contains(TEXT("_Light_")) ||
            Name.Contains(TEXT("Headlight")) || Name.Equals(TEXT("Light"), ESearchCase::IgnoreCase);
    };
    return Matches(Material.MaterialSlotName.ToString()) || Matches(Material.ImportedMaterialSlotName.ToString())
        || Matches(GetNameSafe(Body->GetMaterial(Slot)));
}

// Project the vehicle's envelope along X once. Slider edits only move the two markers.
class SWyHeadlightPreview : public SLeafWidget
{
public:
    SLATE_BEGIN_ARGS(SWyHeadlightPreview) {}
    SLATE_END_ARGS()

    void Construct(const FArguments&, const USkeletalMesh* Mesh)
    {
        Bounds = Mesh->GetImportedBounds().GetBox();
        if (const auto* LOD = HeadlightLOD(Mesh))
        {
            const auto& Vertices = LOD->StaticVertexBuffers.PositionVertexBuffer;
            constexpr int32 NumSlices = 64;
            TArray<FBox> Slices;
            Slices.Init(FBox(ForceInit), NumSlices);
            const double Length = FMath::Max(Bounds.GetSize().X, 1.0);
            for (uint32 I = 0; I < Vertices.GetNumVertices(); ++I)
            {
                const FVector Point(Vertices.VertexPosition(I));
                if (!Point.ContainsNaN())
                {
                    const double X = (Point.X - Bounds.Min.X) / Length;
                    Slices[FMath::Clamp(FMath::FloorToInt(X * NumSlices), 0, NumSlices - 1)] += Point;
                }
            }
            for (const FBox& Slice : Slices)
                if (Slice.IsValid)
                    Outline.Add(Slice);
        }
        if (Outline.Num() < 2)
        {
            Outline.Reset();
            Outline.Emplace(Bounds.Min, FVector(Bounds.Min.X, Bounds.Max.Y, Bounds.Max.Z));
            Outline.Emplace(FVector(Bounds.Max.X, Bounds.Min.Y, Bounds.Min.Z), Bounds.Max);
        }
    }

    TOptional<FVector> Positions[2];
    FBox Bounds = FBox(ForceInit);
    bool bAccepted = false;

    void SetCoordinate(int32 Side, int32 Axis, double Value)
    {
        if (FMath::IsFinite(Value))
        {
            Positions[Side].GetValue()[Axis] = Value;
            Invalidate(EInvalidateWidgetReason::Paint);
        }
    }

    bool CanAccept() const
    {
        for (int32 Side = 0; Side < 2; ++Side)
        {
            if (!Positions[Side])
                continue;
            const FVector& P = Positions[Side].GetValue();
            if (P.ContainsNaN() || P.X <= Bounds.GetCenter().X || (Side == 0 ? P.Y >= 0 : P.Y <= 0)
                || !Bounds.ExpandBy(20.0).IsInsideOrOn(P))
                return false;
        }
        return true;
    }

    static FLinearColor MarkerColor(int32 Side)
    {
        return Side == 0 ? FLinearColor(0.12f, 0.77f, 1.f) : FLinearColor(1.f, 0.55f, 0.09f);
    }

private:
    TArray<FBox> Outline;

    virtual FVector2D ComputeDesiredSize(float) const override { return FVector2D(540, 144); }

    virtual int32 OnPaint(const FPaintArgs&, const FGeometry& Geometry, const FSlateRect&,
        FSlateWindowElementList& Elements, int32 Layer, const FWidgetStyle&, bool) const override
    {
        const FVector2f Size(Geometry.GetLocalSize());
        const FVector Span = Bounds.GetSize() + FVector(40.0);
        const float Scale = float(FMath::Min((Size.X * 0.5 - 16.0) / Span.X, (Size.Y - 16.0) / FMath::Max(Span.Y, Span.Z)));
        for (int32 View = 0; View < 2; ++View)
        {
            const auto Project = [&](const FVector& Point)
            {
                const FVector P = Point - Bounds.GetCenter();
                return FVector2f(Size.X * (View ? 0.75f : 0.25f), Size.Y * 0.5f)
                    + FVector2f(float(P.X), float(View ? -P.Z : P.Y)) * Scale;
            };
            TArray<FVector2f> Line;
            for (const FBox& Slice : Outline)
                Line.Add(Project(Slice.Min));
            for (int32 I = Outline.Num() - 1; I >= 0; --I)
                Line.Add(Project(Outline[I].Max));
            Line.Add(Project(Outline[0].Min));
            FSlateDrawElement::MakeLines(Elements, Layer, Geometry.ToPaintGeometry(), MoveTemp(Line),
                ESlateDrawEffect::None, FLinearColor(0.46f, 0.51f, 0.58f), true, 1.5f);
            for (int32 Side = 0; Side < 2; ++Side)
            {
                if (!Positions[Side] || !Bounds.ExpandBy(20.0).IsInsideOrOn(Positions[Side].GetValue()))
                    continue;
                const FVector2f Point = Project(Positions[Side].GetValue());
                // Concentric rings keep both lights visible when they coincide in side view.
                TArray<FVector2f> Ring;
                for (int32 I = 0; I <= 20; ++I)
                {
                    const float A = float(I) * UE_PI / 10.f;
                    Ring.Add(Point + FVector2f(FMath::Cos(A), FMath::Sin(A)) * (Side ? 3.f : 6.f));
                }
                FSlateDrawElement::MakeLines(Elements, Layer + 1, Geometry.ToPaintGeometry(), MoveTemp(Ring),
                    ESlateDrawEffect::None, MarkerColor(Side), true, 2.f);
            }
        }
        return Layer + 1;
    }
};
}

bool WyEstimateHeadlights(USkeletalMeshComponent* Body, FVector& Left, FVector& Right)
{
    const USkeletalMesh* Mesh = Body ? Body->GetSkeletalMeshAsset() : nullptr;
    const auto* LOD = HeadlightLOD(Mesh);
    if (!LOD || !LOD->MultiSizeIndexContainer.IsIndexBufferValid())
        return false;

    const auto& Vertices = LOD->StaticVertexBuffers.PositionVertexBuffer;
    const auto* Info = Mesh->GetLODInfo(0);
    const FBox Bounds = Mesh->GetImportedBounds().GetBox();
    const FVector Extent = Bounds.GetExtent();
    TArray<uint32> Indices;
    LOD->MultiSizeIndexContainer.GetIndexBuffer(Indices);
    TBitArray<> Seen(false, Vertices.GetNumVertices());
    TArray<FVector> Points[2];
    for (int32 I = 0; I < LOD->RenderSections.Num(); ++I)
    {
        const auto& Section = LOD->RenderSections[I];
        const int32 Override = Info && Info->LODMaterialMap.IsValidIndex(I) ? Info->LODMaterialMap[I] : INDEX_NONE;
        const int32 Slot = Mesh->GetMaterials().IsValidIndex(Override) ? Override : int32(Section.MaterialIndex);
        if (!Section.IsValid() || !IsLightSlot(Body, Mesh, Slot))
            continue;
        const uint64 End = uint64(Section.BaseIndex) + uint64(Section.NumTriangles) * 3;
        if (End > uint64(Indices.Num()))
            return false;
        for (uint32 J = Section.BaseIndex; J < End; ++J)
        {
            const uint32 Index = Indices[J];
            if (Index >= Vertices.GetNumVertices() || Seen[Index])
                continue;
            Seen[Index] = true;
            const FVector P(Vertices.VertexPosition(Index));
            // The shared Light material also covers rear lamps, mirror signals and centre strips.
            if (!P.ContainsNaN() && P.X > Bounds.GetCenter().X + Extent.X * 0.4 && FMath::Abs(P.Y) > Extent.Y * 0.15)
                Points[P.Y < 0 ? 0 : 1].Add(P);
        }
    }

    FVector Candidates[2];
    for (int32 Side = 0; Side < 2; ++Side)
    {
        auto& Samples = Points[Side];
        if (Samples.Num() < 6)
            return false;
        for (int32 Axis = 0; Axis < 3; ++Axis)
        {
            Samples.Sort([Axis](const FVector& A, const FVector& B) { return A[Axis] < B[Axis]; });
            Candidates[Side][Axis] = 0.5 * (Samples[(Samples.Num() - 1) / 2][Axis] + Samples[Samples.Num() / 2][Axis]);
        }
    }
    const FVector Error = (Candidates[0] - FVector(Candidates[1].X, -Candidates[1].Y, Candidates[1].Z)).GetAbs();
    if (Error.X > Extent.X * 0.2 || Error.Y > Extent.Y * 0.25 || Error.Z > Extent.Z * 0.25)
        return false;
    Left = Candidates[0];
    Right = Candidates[1];
    return true;
}

bool WyConfirmHeadlights(USkeletalMeshComponent* Body, bool bEstimated, FVector* Left, FVector* Right)
{
    const USkeletalMesh* Mesh = Body ? Body->GetSkeletalMeshAsset() : nullptr;
    if (!Mesh || Mesh->IsCompiling() || !FSlateApplication::IsInitialized() || !FSlateApplication::Get().CanAddModalWindow())
        return false;
    const auto Preview = SNew(SWyHeadlightPreview, Mesh);
    const auto Window = SNew(SWindow)
        .Title(LOCTEXT("Title", "确认前大灯位置"))
        .SizingRule(ESizingRule::Autosized).SupportsMaximize(false).SupportsMinimize(false);
    const TWeakPtr<SWindow> WeakWindow = Window;
    const auto Rows = SNew(SVerticalBox);
    for (int32 Side = 0; Side < 2; ++Side)
    {
        const FVector* Input = Side == 0 ? Left : Right;
        if (!Input)
            continue;
        Preview->Positions[Side] = bEstimated ? *Input : FVector::ZeroVector;
        const auto Row = SNew(SHorizontalBox);
        Row->AddSlot().AutoWidth().VAlign(VAlign_Center).Padding(0.f, 0.f, 12.f, 0.f)
        [
            SNew(STextBlock).ColorAndOpacity(SWyHeadlightPreview::MarkerColor(Side))
            .Text(Side == 0 ? LOCTEXT("Left", "左前灯") : LOCTEXT("Right", "右前灯"))
        ];
        for (int32 Axis = 0; Axis < 3; ++Axis)
        {
            const TCHAR* Labels[] = {TEXT("X"), TEXT("Y"), TEXT("Z")};
            const auto SetValue = [Preview, Side, Axis](double V) { Preview->SetCoordinate(Side, Axis, V); };
            Row->AddSlot().FillWidth(1.f).Padding(4.f, 0.f)
            [
                SNew(SNumericEntryBox<double>)
                .Label()[SNew(STextBlock).Text(FText::FromString(Labels[Axis]))]
                .LabelVAlign(VAlign_Center).AllowSpin(true).MaxFractionalDigits(3)
                .MinSliderValue(Preview->Bounds.Min[Axis] - 20.0).MaxSliderValue(Preview->Bounds.Max[Axis] + 20.0)
                .Value_Lambda([Preview, Side, Axis]() -> TOptional<double> { return Preview->Positions[Side].GetValue()[Axis]; })
                .OnValueChanged_Lambda(SetValue)
                .OnValueCommitted_Lambda([SetValue](double V, ETextCommit::Type) { SetValue(V); })
            ];
        }
        Rows->AddSlot().AutoHeight().Padding(0.f, 4.f)[Row];
    }
    Window->SetContent(
        SNew(SBorder).Padding(16.f)
        [
            SNew(SVerticalBox)
            + SVerticalBox::Slot().AutoHeight().Padding(0.f, 0.f, 0.f, 10.f)
            [
                SNew(STextBlock).Text(bEstimated
                    ? LOCTEXT("Estimate", "已按灯罩网格估算位置。请核对车身参考姿势下的坐标（厘米）。")
                    : LOCTEXT("Manual", "未能可靠识别灯罩。请填写车身参考姿势下的坐标（厘米）。"))
            ]
            + SVerticalBox::Slot().AutoHeight()
            [
                SNew(SHorizontalBox)
                + SHorizontalBox::Slot().HAlign(HAlign_Center)[SNew(STextBlock).Text(LOCTEXT("Top", "俯视 · 车头向右"))]
                + SHorizontalBox::Slot().HAlign(HAlign_Center)[SNew(STextBlock).Text(LOCTEXT("Side", "侧视 · 车头向右"))]
            ]
            + SVerticalBox::Slot().AutoHeight()[Preview]
            + SVerticalBox::Slot().AutoHeight()[Rows]
            + SVerticalBox::Slot().AutoHeight().Padding(0.f, 12.f, 0.f, 0.f)
            [
                SNew(SHorizontalBox)
                + SHorizontalBox::Slot().FillWidth(1.f).VAlign(VAlign_Center)
                [
                    SNew(STextBlock).Text(LOCTEXT("Hint", "位置需靠近车身前半部，左 Y < 0，右 Y > 0。"))
                ]
                + SHorizontalBox::Slot().AutoWidth().Padding(6.f, 0.f)
                [
                    SNew(SButton).Text(LOCTEXT("Cancel", "取消")).OnClicked_Lambda([WeakWindow]()
                    {
                        if (const auto Dialog = WeakWindow.Pin())
                            Dialog->RequestDestroyWindow();
                        return FReply::Handled();
                    })
                ]
                + SHorizontalBox::Slot().AutoWidth()
                [
                    SNew(SButton).ButtonStyle(FAppStyle::Get(), "PrimaryButton").Text(LOCTEXT("Create", "确认位置"))
                    .IsEnabled_Lambda([Preview]() { return Preview->CanAccept(); })
                    .OnClicked_Lambda([Preview, WeakWindow]()
                    {
                        if (const auto Dialog = WeakWindow.Pin(); Dialog && Preview->CanAccept())
                        {
                            Preview->bAccepted = true;
                            Dialog->RequestDestroyWindow();
                        }
                        return FReply::Handled();
                    })
                ]
            ]
        ]);
    auto& Slate = FSlateApplication::Get();
    Slate.AddModalWindow(Window, Slate.FindBestParentWindowForDialogs(nullptr));
    if (!Preview->bAccepted)
        return false;
    if (Left)
        *Left = Preview->Positions[0].GetValue();
    if (Right)
        *Right = Preview->Positions[1].GetValue();
    return true;
}

#undef LOCTEXT_NAMESPACE
