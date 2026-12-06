# 印章按 `StampAnnot` 的 `Clip` 裁剪

## 现象

样本 `骑缝章.ofd` 是骑缝章：同一个印章（42 × 42 mm）在每一页都盖同一处，但每页只露出印章的一道
竖条，条的位置逐页推进。所有页叠起来，那些竖条拼成一个完整的印章。

我们的阅读器每一页把整个印章都画出来（只被页面框切掉超出页面的部分）。于是：

- 每一页看到的都是印章的左半部分，而不是文档指定的那一道竖条；
- 相邻页看起来完全一样，叠起来拼不出印章 —— 也就是“跨页不一致”。

## 证据

`Doc_0/Signs/Sign_0/Signature.xml` 的 `StampAnnot`（第 238～242 页，原文摘录）：

| PageRef | Boundary | Clip |
| --- | --- | --- |
| 238 | `201.1489 5.4971 42 42` | `6.6316 0 2.2105 42` |
| 239 | `198.9384 5.4971 42 42` | `8.8421 0 2.2105 42` |
| 240 | `196.7454 5.4971 42 42` | `11.0526 0 2.2105 42` |

`PageRef` 逐页变化的两列正好互相抵消：`Boundary.x + Clip.x = 207.78` 在每一页都相同，条宽
`2.2105 mm` 也相同。也就是说：**印章的摆放位置随页移动，而露出的那一块（`Clip`）随之在印章内部
平移，落在页面上的区域固定不动**（207.78～209.99 mm，正好贴着 209.99 mm 的页面右边缘）。

这同时说明了 `Clip` 的坐标属于哪一套：它必须是**印章自己的坐标**（相对 `Boundary` 左上角）。若按
页面绝对坐标理解，`6.63 0 2.21 42` 会落在页面左侧，与印章所在的右边缘毫无关系。

当前渲染（第 238 页，右缘放大）：从 201.15 mm 一直画到页面边缘，8.85 mm 宽的一整块印章 —— 就是
整个印章被页面框切出来的样子，而不是 `Clip` 指定的那 2.21 mm。

## 根因

`Clip` 被完整读进了 schema（`schema::StampAnnot::clip`，`Signature.xsd` 里 `use` 可选），但：

1. `ofd::SealStamp` 没有这个字段，`read_seals` 读完就丢了；
2. `ViewCore::append_seals` 只按 `Boundary` 缩放摆放，外面除了页面框没有任何裁剪。

## 做法

- `ofd::SealStamp` 增 `std::optional<BBox> clip`（毫单位，相对 `Boundary` 左上角）；
  `read_seals` 从 `StampAnnot@Clip` 填进去。
- `ViewCore::append_seals` 在把印章画进列表时，先推一个 `ClipItem`，再 `append_transformed`，
  最后推 `ClipPopItem`。裁剪矩形在页面坐标里是 `(boundary.x + clip.x, boundary.y + clip.y,
  clip.w, clip.h)`，转成 DIP。
- 没有 `Clip` 的签章不推裁剪（`Sign_1`/`Sign_2` 那种整章盖章的原样不动）。
- 印章仍然包在页面框里（先前的决定）：两层 Clip 嵌套，取交集。

## 被否掉的做法

- **在印章页自己的坐标系里裁剪**：把 `Clip` 传给 `append_transformed`，让它在印章空间里裁。结果
  与上面等价（这里只有平移和等比缩放），但要把裁剪塞进变换函数，多一层间接。
- **用 `Clip` 当摆放框**（缩放并平移到 `Clip`）：会把印章压扁成一条，而不是露出它的一道。样本数据
  里 `Boundary` 恒为 42 × 42、`Clip` 只有 2.21 mm 宽，二者语义不同。
- **不接受 `Clip`（保持现状）**：就是这次要修的现象。

## 代价与边界

- `Clip` 面积为 0：印章画不上任何东西，与“页面框面积为 0 就什么都不画”一致。
- `Clip` 超出 `Boundary`：多出来的部分是印章之外，自然为空。
- 印章图样比 `Boundary` 小（长宽比不同被留白）：`Clip` 相对 `Boundary` 原点，落点不受影响。

## 测试

- `view_cuts_a_seal_to_the_clip_its_stamp_declares`：列表里印章被一对 `ClipItem` 包住，四个角在
  `Boundary + Clip` 给出的位置（96～100 mm × 8～28 mm）。
- `view_paints_only_the_slice_of_the_seal_the_clip_names`：印章页整幅铺红，渲染后只有那条竖条是红
  的，`Clip` 两侧仍是白纸。
