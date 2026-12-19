//
// Created by Wesly Zhong on 2025/11/13.
//

#include "ModuleContainer.h"
#include "BaseModule.h"

void ModuleContainer::registerModule(BaseModule *module){
    if (module != nullptr) {
        modules.push_back(module);
    }
}

void ModuleContainer::clear(){
    // 先取走再逐个销毁：模块析构过程中不会再被本容器重复释放
    std::vector<BaseModule *> pending;
    pending.swap(modules);
    for (BaseModule *module : pending) {
        delete module;
    }
}