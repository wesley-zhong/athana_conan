//
// Created by Wesly Zhong on 2025/11/15.
//

#ifndef ATHENA_BASEMODULE_H
#define ATHENA_BASEMODULE_H

// 这里只放前向声明，不能 #include "objs/Player.h"：
// Player.h 反向包含 module/Module.h（模块挂在 Player 上），含进来构成循环包含，
// 先包含 Player.h 的编译单元走到这里时 guard 已生效，拿到的是未声明的 Player
class Player;

// 模块基类：析构必须是虚的——模块统一经 BaseModule* 保管和销毁（ModuleContainer::clear），
// 非虚析构会让 Module<DO> 的 ~Module 不执行，dataDO_ 泄漏
class BaseModule
{
public:
    BaseModule(Player* player)
    {
        owner = player;
    }

    virtual ~BaseModule() = default;

    // 重置为“新对象”状态：Player 从对象池取出复用时调用。模块对象本身保留（构造带
    // owner/dao 绑定，重建没有意义），只清掉上一局留下的数据。默认实现清脏标记；
    // 持有数据的派生类必须覆盖并释放自己的数据对象
    virtual void reset()
    {
        is_dirty = false;
    }

    virtual void onLogin() = 0;

    virtual void onLogout() = 0;

    virtual void loadDataFromDB() =0;

    virtual void saveDataToDB() =0;

    virtual void markDirty()
    {
        is_dirty = true;
    }

protected:
    Player* owner;
    // 必须就地初始化：未初始化时 saveDataToDB 的 if (!is_dirty) 读到随机值，可能凭空落库
    bool is_dirty = false;
};


#endif //ATHENA_BASEMODULE_H
