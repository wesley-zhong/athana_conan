//
// Created by Wesly Zhong on 2025/11/13.
//

#ifndef GAME_MODULECONTAINER_H
#define GAME_MODULECONTAINER_H

#include <functional>
#include<vector>
class BaseModule;

// Player 上的模块集合。模块由 Player::initModules 创建，容器只保管裸指针；
// Player 是对象池对象（析构只在下一次 acquire 时发生），所以每局结束必须显式
// clear() 释放模块，不能指望析构函数
class ModuleContainer {
public:
    ModuleContainer() = default;

    // 不可拷贝/移动：模块的 owner 指针绑定了创建它的 Player
    ModuleContainer(const ModuleContainer&) = delete;
    ModuleContainer& operator=(const ModuleContainer&) = delete;

    ~ModuleContainer()
    {
        clear();
    }

    void registerModule(BaseModule *module);

    // 释放全部模块。重复调用安全，之后可以重新 registerModule
    void clear();

    void forEach(std::function<void(BaseModule *)> onCall) {
        for (auto it: modules) {
            onCall(it);
        }
    }

    bool empty() const {
        return modules.empty();
    }

private:
    std::vector<BaseModule *> modules;

};


#endif //GAME_MODULECONTAINER_H
