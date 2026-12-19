//
// Created by Wesly Zhong on 2025/11/13.
//

#ifndef ATHENA_MODULE_H
#define ATHENA_MODULE_H

#include "BaseModule.h"
#include "dal/mongodb/MongodbDAO.hpp"
// BaseModule.h 只前向声明了 Player；本文件的方法体用到 owner->getPid()，
// 必须包含完整定义。注意只能引 game 的 Player.h，不能是 gateway 的（同名类）
#include "objs/Player.h"
#include "objs/Player.h"

template <typename DO>
class Module : public BaseModule
{
protected:
    DO* dataDO_;
    // 引用成员：子类构造时把自己尚未构造完的 dao_ 绑定进来（见 RoleModule）。
    // 若为值成员，基类构造会在子类 dao_ 构造前拷贝它，拷到未初始化的 std::string
    // 会抛 std::length_error("string too long")。
    dal::MongodbDAO<DO>& dao_;

public:
    Module(Player* player, dal::MongodbDAO<DO>& dao) : BaseModule(player), dataDO_(nullptr), dao_(dao)
    {
    }

    virtual ~Module()
    {
        delete dataDO_;
    }

    // 释放上一局的数据对象并清脏标记。注意 is_dirty 在基类 BaseModule 的 protected 区，
    // 未经限定名会在这里查找不到
    void reset() override
    {
        delete dataDO_;
        dataDO_ = nullptr;
        BaseModule::is_dirty = false;
    }

    virtual void fromDO(DO* pDO) = 0;

    void loadDataFromDB() override
    {
        auto ret = dao_.find_one(owner->getPid());
        if (!ret)
        {
            // 没有库记录, 由子类创建默认 DO
            fromDO(nullptr);
            return;
        }
        // 先释放上一次加载留下的数据对象，再接管新的
        delete dataDO_;
        dataDO_ = new DO(ret.value());
        fromDO(dataDO_);
    }
    void saveDataToDB() override
    {
        if (!is_dirty || dataDO_ == nullptr)
        {
            return;
        }
        dao_.update(*dataDO_);
    }
};


#endif //ATHENA_MODULE_H
