import QtQuick 2.15
import QtQuick.Controls 2.15

import "../components"

// 类别管理页（09 号文档 §4.3）：列出全部统计类别，支持新建、删除与编辑备注。
// 类别名称不可修改（内置"日常统计"连备注外的任何改动都不允许），与后端
// Database::updateCategory 的内置保护一致。
Item {
    id: root

    property int pageIndex: 3

    Flickable {
        anchors.fill: parent
        contentHeight: content.height + 56
        clip: true

        ScrollBar.vertical: ScrollBar {}

        Column {
            id: content

            x: 28
            y: 28
            width: parent.width - 56
            spacing: 16

            Item {
                width: parent.width
                height: 30

                Label {
                    text: qsTr("类别管理")
                    color: theme.text
                    font.pixelSize: 18 * theme.fontScale
                    font.weight: Font.DemiBold
                    anchors.verticalCenter: parent.verticalCenter
                }

                Button {
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    width: 112
                    height: 30
                    text: qsTr("+ 新建类别")
                    onClicked: categoryDialog.openForCreate()
                }
            }

            Rectangle {
                width: parent.width
                height: listCol.implicitHeight + 16
                radius: 12
                color: theme.surface
                border.color: theme.border

                Column {
                    id: listCol
                    x: 20
                    y: 8
                    width: parent.width - 40
                    spacing: 0

                    Repeater {
                        model: sessions.categories

                        delegate: Item {
                            required property var modelData

                            width: listCol.width
                            height: 58

                            Column {
                                anchors.left: parent.left
                                anchors.verticalCenter: parent.verticalCenter
                                width: parent.width - 180
                                spacing: 3

                                Row {
                                    spacing: 6

                                    Label {
                                        text: modelData.name
                                              + (modelData.id === sessions.activeCategoryId
                                                 ? qsTr("（当前）") : "")
                                        color: theme.text
                                        font.pixelSize: 13
                                    }
                                    // 内置标记（名称不可改、不可删）
                                    Rectangle {
                                        visible: modelData.isBuiltin
                                        width: builtinLabel.implicitWidth + 12
                                        height: 16
                                        radius: 8
                                        color: theme.bg
                                        border.color: theme.border
                                        anchors.verticalCenter: parent.verticalCenter

                                        Label {
                                            id: builtinLabel
                                            anchors.centerIn: parent
                                            text: qsTr("内置")
                                            color: theme.textDim
                                            font.pixelSize: 10
                                        }
                                    }
                                }
                                Label {
                                    width: parent.width
                                    text: modelData.remark !== "" ? modelData.remark
                                                                  : qsTr("暂无备注")
                                    color: theme.textDim
                                    font.pixelSize: 11
                                    elide: Text.ElideRight
                                }
                            }

                            Button {
                                anchors.right: deleteBtn.left
                                anchors.rightMargin: 8
                                anchors.verticalCenter: parent.verticalCenter
                                width: 84
                                height: 28
                                text: qsTr("编辑备注")
                                onClicked: remarkDialog.openFor(modelData.id, modelData.name,
                                                                 modelData.remark)
                            }

                            Button {
                                id: deleteBtn
                                visible: !modelData.isBuiltin
                                anchors.right: parent.right
                                anchors.verticalCenter: parent.verticalCenter
                                width: 64
                                height: 28
                                text: qsTr("删除")
                                onClicked: deleteDialog.openFor(modelData.id, modelData.name)
                            }

                            Rectangle {
                                anchors.bottom: parent.bottom
                                width: parent.width
                                height: 1
                                color: theme.border
                            }
                        }
                    }
                }
            }

            Label {
                width: parent.width
                text: qsTr("类别名称创建后不可修改，仅可编辑备注；内置的“日常统计”不可删除，删除其它类别后其历史数据仍计入“全部类别”。")
                color: theme.textDim
                font.pixelSize: 11
                wrapMode: Text.WordWrap
            }
        }
    }

    // 新建类别（名称 + 备注 + 是否立即开始）
    CategoryDialog {
        id: categoryDialog
    }

    // 删除类别二次确认（09 号文档 Q3）：说明历史数据保留，避免误删
    Dialog {
        id: deleteDialog

        modal: true
        anchors.centerIn: parent
        width: 400
        title: qsTr("删除统计类别")

        property int categoryId: -1
        property string categoryName: ""

        function openFor(id, name) {
            categoryId = id
            categoryName = name
            open()
        }

        background: Rectangle {
            color: theme.surface
            radius: 10
            border.color: theme.border
        }

        contentItem: Column {
            spacing: 10

            Label {
                width: parent.width
                wrapMode: Text.WordWrap
                text: qsTr("确定要删除类别“%1”吗？").arg(deleteDialog.categoryName)
                color: theme.text
                font.pixelSize: 13
            }
            Label {
                width: parent.width
                wrapMode: Text.WordWrap
                text: qsTr("删除后该类别不再可选；其历史统计数据仍会保留，并继续计入“全部类别”。")
                color: theme.textDim
                font.pixelSize: 11
            }
        }

        footer: DialogButtonBox {
            Button {
                text: qsTr("删除")
                DialogButtonBox.buttonRole: DialogButtonBox.DestructiveRole
                onClicked: {
                    sessions.removeCategory(deleteDialog.categoryId)
                    deleteDialog.close()
                }
            }
            Button {
                flat: true
                text: qsTr("取消")
                DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
                onClicked: deleteDialog.close()
            }
        }
    }

    // 编辑备注：名称只读，仅开放备注输入（内置类别同样允许改备注）
    Dialog {
        id: remarkDialog

        modal: true
        anchors.centerIn: parent
        width: 400
        title: qsTr("编辑备注")

        property int categoryId: -1
        property string categoryName: ""

        function openFor(id, name, remark) {
            categoryId = id
            categoryName = name
            remarkField.text = remark
            open()
        }

        background: Rectangle {
            color: theme.surface
            radius: 10
            border.color: theme.border
        }

        contentItem: Column {
            spacing: 12

            Label {
                text: qsTr("类别名称")
                color: theme.textDim
                font.pixelSize: 12
            }
            Label {
                text: remarkDialog.categoryName
                color: theme.textDim
                font.pixelSize: 13
            }

            Label {
                text: qsTr("备注")
                color: theme.textDim
                font.pixelSize: 12
            }
            TextField {
                id: remarkField
                width: parent.width
                placeholderText: qsTr("可选")
                font.pixelSize: 13
            }
        }

        footer: DialogButtonBox {
            Button {
                text: qsTr("保存")
                DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole
                onClicked: {
                    sessions.updateCategoryRemark(remarkDialog.categoryId, remarkField.text)
                    remarkDialog.close()
                }
            }
            Button {
                flat: true
                text: qsTr("取消")
                DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
                onClicked: remarkDialog.close()
            }
        }
    }
}
