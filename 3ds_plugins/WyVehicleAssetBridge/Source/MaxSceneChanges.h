#pragma once

#include <memory>
#include <set>

struct WyMaxDirtyNodes
{
    std::set<unsigned long> handles;
    bool rescanAll = false;
};

// Held for one bridge task. All methods, including destruction, run on Max's main thread.
class WyMaxSceneChanges final
{
  public:
    explicit WyMaxSceneChanges(bool collectNodes = false);
    ~WyMaxSceneChanges();
    WyMaxSceneChanges(const WyMaxSceneChanges&) = delete;
    WyMaxSceneChanges& operator=(const WyMaxSceneChanges&) = delete;

    void Check();
    void AcceptOwnChanges();
    WyMaxDirtyNodes Drain();

  private:
    class Observer;
    std::unique_ptr<Observer> observer_;
};
