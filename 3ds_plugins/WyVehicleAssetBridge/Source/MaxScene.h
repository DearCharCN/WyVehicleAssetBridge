#pragma once
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>
#include <nlohmann/json.hpp>

// Runs one SDK callback on Max's main thread and waits for its result.
using WySceneCall = std::function<nlohmann::json(std::function<nlohmann::json()>)>;
class WyMaxSceneChanged : public std::runtime_error
{
  public:
    using std::runtime_error::runtime_error;
};
// Scope a paint-only callback to one scheduled main-thread SDK call. The
// callback must not pump input or dispatch commands while an undo hold is open.
nlohmann::json WyRunSceneCall(const std::function<nlohmann::json()> &call,
                              const std::function<void()> &repaintProgress);
// The overloads without a dispatcher require the Max main thread.
// Positions are vehicle-space centimetres in UE axes; UVs use UE V.
nlohmann::json WyReadScene();
nlohmann::json WyReadSceneContext();
nlohmann::json WyReadScene(const WySceneCall &onMain);
nlohmann::json WyReadScene(const WySceneCall &onMain, bool includeOutlineNodes);
// A null filter reads every scope. An empty filter reads only the scene index.
// BodyCollider requests the complete group; BodyCollider/<name> requests one
// child mesh. If both are selected, the group covers the child.
nlohmann::json WyReadSceneItems(const WySceneCall &onMain, bool includeOutlineNodes,
                                const std::set<std::string> *ids);
// Material renames do not reliably send node events. Poll shared material
// bindings on the main thread without evaluating meshes or enumerating faces.
class WySceneMaterialWatch
{
  public:
    std::set<unsigned long> Poll(bool rebuildNodeList = false);
  private:
    std::map<unsigned long, std::uintptr_t> nodeMaterials_;
    std::map<std::uintptr_t, std::vector<std::pair<int, std::string>>> bindings_;
    bool initialized_ = false;
};
// These selection keys belong to the current Max scene and never go on the wire.
void WyInvalidateSceneSelectionKeys();
void WySelectSceneNode(const nlohmann::json &key);
void WyRevealSelectionInExplorers();
void WyWriteScene(const nlohmann::json &items);
struct WyColliderBuildSettings
{
    bool split = false;
    std::optional<double> worldZCm;
    std::int32_t maxHullVertices = -1;
    double degenerateEdgeTolerance = 0;
    double skipAtHullDistanceAbsolute = 0;
    double skipAtHullDistanceAsFraction = 2.e-7;

    static bool ValidMaxHullVertices(double value)
    {
        return value >= std::numeric_limits<std::int32_t>::min() && value <= std::numeric_limits<std::int32_t>::max() &&
               value == std::trunc(value) && (value <= 0 || value >= 4);
    }
    static bool ValidHullTolerance(double value) { return std::isfinite(value) && value >= 0; }

    nlohmann::json HullParameters() const;
};
WyColliderBuildSettings WyReadColliderBuildSettings();
void WyWriteScene(const nlohmann::json &items, const WySceneCall &commit, const WyColliderBuildSettings *buildSettings = nullptr);
void WySetVehicleFields(const nlohmann::json &fields);
// Geometry-only input for hull generation; does not require metadata or Skin.
nlohmann::json WyReadColliderInput();
nlohmann::json WyReadColliderInput(const WySceneCall &onMain, nlohmann::json *worldZ = nullptr);
bool WyHasColliderMeshes();

// Centimetres per Max system unit when there is geometry to preview.
std::optional<double> WyColliderPreviewUnitScale(int time);
