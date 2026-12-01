import QtQuick 2.15
import QtQuick.Controls 2.15

// 新建统计类别（09 号文档 §4.4；04 号文档 §2.1）：
// 名称必填 + 备注可选 + "创建后立即开始统计"（默认勾选，Q2）。
Dialog {
    id: dialog

    modal: true
    anchors.centerIn: parent
    width: 400
    title: qsTr("新建统计类别")

    property string nameError: ""

    function openForCreate() {
        nameField.text = ""
        remarkField.text = ""
        activateBox.checked = true
        dialog.nameError = ""
        dialog.open()
    }

    background: Rectangle {
        color: theme.surface
        radius: 10
        border.color: theme.border
    }

    contentItem: Column {
        spacing: 12

        Label {
            text: qsTr("名称")
            color: theme.textDim
            font.pixelSize: 12
        }
        TextField {
            id: nameField
            width: parent.width
            placeholderText: qsTr("例如：项目 Alpha")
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
            placeholderText: qsTr("可选，例如某个工作阶段/某个程序")
            font.pixelSize: 13
        }

        CheckBox {
            id: activateBox
            checked: true
            text: qsTr("创建后立即开始统计")
            font.pixelSize: 12
        }

        Label {
            visible: dialog.nameError !== ""
            width: parent.width
            text: dialog.nameError
            color: "#F0B429"
            font.pixelSize: 11
            wrapMode: Text.WordWrap
        }
    }

    footer: DialogButtonBox {
        Button {
            text: qsTr("创建")
            DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole
            onClicked: {
                const id = sessions.createCategory(nameField.text, remarkField.text,
                                                   activateBox.checked)
                if (id < 0) {
                    dialog.nameError = qsTr("名称不能为空或已存在")
                    return
                }
                dialog.close()
            }
        }
        Button {
            flat: true
            text: qsTr("取消")
            DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
            onClicked: dialog.close()
        }
    }
}
