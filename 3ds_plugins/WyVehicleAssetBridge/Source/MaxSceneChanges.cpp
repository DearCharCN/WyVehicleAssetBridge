#include "MaxSceneChanges.h"
#include "MaxScene.h"
#include <max.h>
#include <ISceneEventManager.h>
#include <stdexcept>

class WyMaxSceneChanges::Observer final : public INodeEventCallback
{
  public:
    explicit Observer(bool collectNodes) : collect_(collectNodes), context_(WyReadSceneContext()), manager_(GetISceneEventManager())
    {
        materials_.Poll(true);
        if (!manager_ || !(key_ = manager_->RegisterCallback(this, TRUE)))
            throw std::runtime_error("无法监听 Max 场景更改。");
        manager_->ResetMessages(key_);
    }
    ~Observer()
    {
        manager_->UnRegisterCallback(key_);
    }
    void Check()
    {
        manager_->TriggerMessages(key_);
        if (changed_ || context_ != WyReadSceneContext() || !materials_.Poll().empty())
            throw WyMaxSceneChanged("任务期间 Max 场景数据已更改，正在重新比对。");
    }
    void AcceptOwnChanges()
    {
        // Only a mutation initiated by the bridge may advance the baseline.
        // Its undo record and dependent-object notifications belong to that same edit.
        manager_->ResetMessages(key_);
        changed_ = false;
        materials_.Poll(true);
        context_ = WyReadSceneContext();
    }

    WyMaxDirtyNodes Drain()
    {
        manager_->TriggerMessages(key_);
        const auto context = WyReadSceneContext();
        dirty_.rescanAll |= context != context_;
        const auto materials = materials_.Poll(dirty_.rescanAll);
        dirty_.handles.insert(materials.begin(), materials.end());
        context_ = context;
        WyMaxDirtyNodes drained;
        std::swap(drained, dirty_);
        changed_ = false;
        return drained;
    }
    void Added(NodeKeyTab& nodes) override { Mark(nodes, true); }
    void Deleted(NodeKeyTab& nodes) override { Mark(nodes, true); }
    void LinkChanged(NodeKeyTab& nodes) override { Mark(nodes, true); }
    void GroupChanged(NodeKeyTab& nodes) override { Mark(nodes, true); }
    void HierarchyOtherEvent(NodeKeyTab& nodes) override { Mark(nodes, true); }
    void NameChanged(NodeKeyTab& nodes) override { Mark(nodes, true); }
    void UserPropertiesChanged(NodeKeyTab& nodes) override { Mark(nodes, true); }
    void ModelStructured(NodeKeyTab& nodes) override { Mark(nodes, false); }
    void GeometryChanged(NodeKeyTab& nodes) override { Mark(nodes, false); }
    void TopologyChanged(NodeKeyTab& nodes) override { Mark(nodes, false); }
    void MappingChanged(NodeKeyTab& nodes) override { Mark(nodes, false); }
    void ExtentionChannelChanged(NodeKeyTab& nodes) override { Mark(nodes, false); }
    void ModelOtherEvent(NodeKeyTab& nodes) override { Mark(nodes, false); }
    void ControllerStructured(NodeKeyTab& nodes) override { Mark(nodes, false); }
    void ControllerOtherEvent(NodeKeyTab& nodes) override { Mark(nodes, false); }
    void MaterialStructured(NodeKeyTab& nodes) override { Mark(nodes, false); }
    void MaterialOtherEvent(NodeKeyTab& nodes) override { Mark(nodes, false); }

  private:
    void Mark(NodeKeyTab& nodes, bool structural)
    {
        changed_ = true;
        if (!collect_)
            return;
        dirty_.rescanAll |= structural;
        if (!dirty_.rescanAll)
            for (int i = 0; i < nodes.Count(); ++i)
            {
                if (auto* node = NodeEventNamespace::GetNodeByKey(nodes[i]))
                    dirty_.handles.insert(node->GetHandle());
                else
                    dirty_.rescanAll = true;
            }
    }

    bool collect_;
    WySceneMaterialWatch materials_;
    WyMaxDirtyNodes dirty_;
    nlohmann::json context_;
    ISceneEventManager* manager_;
    ISceneEventManager::CallbackKey key_ = 0;
    bool changed_ = false;
};

WyMaxSceneChanges::WyMaxSceneChanges(bool collectNodes) : observer_(std::make_unique<Observer>(collectNodes)) {}
WyMaxSceneChanges::~WyMaxSceneChanges() = default;
void WyMaxSceneChanges::Check() { observer_->Check(); }
void WyMaxSceneChanges::AcceptOwnChanges() { observer_->AcceptOwnChanges(); }
WyMaxDirtyNodes WyMaxSceneChanges::Drain() { return observer_->Drain(); }
