# 产品规范

产品定位见[设计理念](../philosophy/README.md)，当前能力见[产品快照](../snapshot/README.md)。跨产品改动按[产品边界和依赖规范](product-boundary.md)核对[共同原则](product-boundary.md#原则共识)、[违规案例](product-boundary.md#违规案例补充)和涉及的产品。

| 产品 | 约束范围 |
|---|---|
| [Engine](product-boundary.md#engine) | 独立交付、通用接口与运行时对象 |
| [Studio](product-boundary.md#studio) | 引擎调用通道、引擎缺失时的编辑能力、工程与派生物 |
| [Integration](product-boundary.md#integration) | SDK、Pack 元数据与宿主生命周期 |
| [Hub](product-boundary.md#hub) | 公开启动命令、发布物识别与安装管理 |

## 格式归属与兼容性

| 格式 | 维护分区 | 已发布代际的变更 |
|---|---|---|
| Studio 工程 | `HarkenStudio/Schema/Project/` | 兼容变更可沿用同一代际 |
| Pack 元数据 | `HarkenStudio/Schema/PackMetadata/` | 独立判断兼容性，兼容变更可沿用同一代际 |
| Pack 二进制 | `HarkenEngine/Schema/Pack/` | 已发布定义不可改写，格式变化须换代 |

- 开发时修改各分区的 `current/`，检查合同与生成器有效性。普通 PR 不以 `VERSION` 或整树哈希冻结开发内容。
- 正式发布时，当前定义、对应数字目录、生成代码、二进制与安装快照须一致。安装包不携带 `current/`。
- 回流主分支时核对历史合同兼容性，允许主分支继续演进。
