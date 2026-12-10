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
// Validate each export scope offline, releasing its geometry before checking the next one.
nlohmann::json WyPreflightScene();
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
// Blender edits the selected nodes' local rest meshes. State stays in the originating Max process.
nlohmann::json WyBlenderSelection(nlohmann::json& state);
void WyReceiveBlenderMeshes(nlohmann::json& state, const nlohmann::json& rows);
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
std::string WyReadVehicleName();
// Geometry-only input for hull generation; does not require metadata or Skin.
nlohmann::json WyReadColliderInput();
nlohmann::json WyReadColliderInput(const WySceneCall &onMain, nlohmann::json *worldZ = nullptr);
bool WyHasColliderMeshes();

// Capture the selection on the main thread at the time the menu command is invoked.
// Selection and state identify this Max scene and must stay off the wire.
struct WySelectedHullInput
{
    nlohmann::json items = nlohmann::json::array();
    nlohmann::json state = nlohmann::json::object();
    std::vector<std::string> errors;
};
nlohmann::json WySelectedHullNodes();
WySelectedHullInput WyReadSelectedHullInputs(const nlohmann::json &selection, const WySceneCall &onMain);
std::size_t WyReplaceSelectedWithHulls(const nlohmann::json &state, const nlohmann::json &results,
                                      const WySceneCall &onMain, std::vector<std::string> &errors);

// Centimetres per Max system unit when there is geometry to preview.
std::optional<double> WyColliderPreviewUnitScale(int time);
