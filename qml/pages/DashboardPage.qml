import QtQuick 2.15
import QtQuick.Controls 2.15

import CursorFlow.GifPlayer 1.0

import "../components"

// 今日概览（04 号文档 §2.1）：StatCard + 打字动效卡片 + 粒子动态区（4.3）
// + 小时热力图（4.2）+ 采集失败横幅（§6）。
Item {
    id: root

    property int pageIndex: 0
    // 今日分布放大态（任务 6.5）：放大时收起统计卡与粒子区，今日分布填满剩余区域
    property bool expanded: false

    Column {
        id: content

        x: 28
        y: 28
        width: parent.width - 56
        height: parent.height - 56
        spacing: 14

        // 标题 + 类别选择 + 暂停标签
        Item {
            width: parent.width
            height: 30

            Label {
                text: qsTr("今日概览")
                color: theme.text
                font.pixelSize: 18 * theme.fontScale
                font.weight: Font.DemiBold
                anchors.verticalCenter: parent.verticalCenter
            }

            Row {
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                spacing: 8

                // 统计类别选择（09 号文档 §4.1）：切换即变更后续数据归属
                ComboBox {
                    id: categoryBox
                    width: 150
                    height: 28
                    font.pixelSize: 11
                    model: sessions.categories
                    textRole: "name"

                    function syncIndex() {
                        const list = sessions.categories
                        for (let i = 0; i < list.length; ++i) {
                            if (list[i].id === sessions.activeCategoryId) {
                                currentIndex = i
                                return
                            }
                        }
                        currentIndex = -1
                    }

                    Component.onCompleted: syncIndex()
                    onActivated: {
                        const list = sessions.categories
                        if (index >= 0 && index < list.length) {
                            sessions.switchCategory(list[index].id)
                        }
                    }
                }

                // 新建类别（弹 CategoryDialog）
                Rectangle {
                    width: 28
                    height: 28
                    radius: 8
                    color: addBtn.containsMouse ? theme.border : "transparent"
                    border.color: theme.border

                    Label {
                        anchors.centerIn: parent
                        text: "+"
                        color: theme.text
                        font.pixelSize: 15
                    }
                    MouseArea {
                        id: addBtn
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: categoryDialog.openForCreate()
                    }
                }

                // 采集暂停标签（04 号文档 §6）
                Rectangle {
                    visible: stats.capturePaused
                    width: badgeRow.implicitWidth + 20
                    height: 26
                    radius: 13
                    color: theme.surface
                    border.color: theme.border

                    Row {
                        id: badgeRow
                        anchors.centerIn: parent
                        spacing: 6
                        Rectangle {
                            width: 8
                            height: 8
                            radius: 4
                            color: "#F0B429"
                            anchors.verticalCenter: parent.verticalCenter
                        }
                        Label {
                            text: qsTr("已暂停")
                            color: theme.textDim
                            font.pixelSize: 12
                            anchors.verticalCenter: parent.verticalCenter
                        }
                    }
                }
            }
        }

        Connections {
            target: sessions
            // 延后一拍：等待 ComboBox 的 model 绑定先完成重建
            function onActiveChanged() { Qt.callLater(categoryBox.syncIndex) }
            function onCategoriesChanged() { Qt.callLater(categoryBox.syncIndex) }
        }

        CategoryDialog {
            id: categoryDialog
        }

        // 每日简报条（M5 7.2，PRD 3.8.4，07 号文档 §4）：当日工作强度文案，
        // 由 FunFactsController 生成（当日确定性，不重复抖动）；无活动时隐藏
        Rectangle {
            visible: funFacts.todayBrief !== ""
            width: parent.width
            height: briefLabel.implicitHeight + 22
            radius: 8
            color: theme.surface

            Row {
                anchors.verticalCenter: parent.verticalCenter
                anchors.left: parent.left
                anchors.leftMargin: 16
                spacing: 10

                Rectangle {
                    width: 3
                    height: briefLabel.implicitHeight
                    radius: 1.5
                    color: theme.secondary
                    anchors.verticalCenter: parent.verticalCenter
                }
                Label {
                    id: briefLabel
                    width: 560
                    text: funFacts.todayBrief
                    color: theme.textDim
                    font.pixelSize: 12
                    wrapMode: Text.WordWrap
                    anchors.verticalCenter: parent.verticalCenter
                }
            }
        }

        // 采集失败横幅（04 号文档 §6：原因 + 引导，如 macOS 辅助功能授权路径）
        Rectangle {
            id: errorBanner
            visible: stats.captureError !== ""
            width: parent.width
            height: Math.max(36, errorLabel.implicitHeight + 20)
            radius: 8
            color: theme.surface
            border.color: "#F0B429"

            Label {
                id: errorLabel
                anchors.centerIn: parent
                width: parent.width - 32
                text: stats.captureError
                color: theme.text
                font.pixelSize: 12
                wrapMode: Text.WordWrap
                horizontalAlignment: Text.AlignHCenter
            }
        }

        Row {
            id: cardsRow

            // 动效卡片是否显示（GIF 总开关 + 全局动效联动）
            property bool gifOn: settings.gifEnabled && settings.animationsEnabled

            width: parent.width
            height: root.expanded ? 0 : 120
            clip: true
            spacing: 16

            Behavior on height {
                NumberAnimation { duration: 260; easing.type: Easing.InOutCubic }
            }

            // 显式实例（不用 Repeater）：value 绑定随 todayChanged 逐卡片动画，
            // 避免数组 model 重建导致动画重置；
            // 动效卡片开启时四等分，关闭时三等分
            StatCard {
                width: cardsRow.gifOn ? (cardsRow.width - 48) / 4 : (cardsRow.width - 32) / 3
                height: 120
                label: qsTr("鼠标距离")
                mode: "distance"
                value: stats.todayDistanceM
                accent: theme.primary
            }
            StatCard {
                width: cardsRow.gifOn ? (cardsRow.width - 48) / 4 : (cardsRow.width - 32) / 3
                height: 120
                label: qsTr("按键总数")
                mode: "count"
                value: stats.todayKeyPresses
                accent: theme.secondary
            }
            StatCard {
                width: cardsRow.gifOn ? (cardsRow.width - 48) / 4 : (cardsRow.width - 32) / 3
                height: 120
                label: qsTr("活跃时长")
                mode: "minutes"
                value: stats.todayActiveMinutes
                accent: theme.primary
            }

            // 打字动效卡片（M7，PRD 3.10.3）：GIF 随实时按键速度调速，
            // 空闲时以最低倍率持续播放，不完全静止
            Rectangle {
                id: gifCard
                visible: cardsRow.gifOn
                width: (cardsRow.width - 48) / 4
                height: 120
                radius: 12
                color: theme.surface
                border.color: theme.border

                GifPlayer {
                    id: cardGif
                    source: settings.gifSource
                    speed: settings.gifCurrentSpeed
                    playing: gifCard.visible
                }

                Image {
                    id: cardGifImage
                    anchors.centerIn: parent
                    width: Math.min(parent.width, parent.height) * 0.6
                    height: width
                    // 帧序号拼进 URL：QML 认为 URL 变化才会重新向 provider 取帧
                    property int frameTick: 0
                    source: cardGif.imageUrl + "?f=" + frameTick
                    cache: false
                    asynchronous: false
                    fillMode: Image.PreserveAspectFit

                    Connections {
                        target: cardGif
                        function onFrameChanged() { cardGifImage.frameTick += 1 }
                        function onSourceChanged() { cardGifImage.frameTick += 1 }
                    }
                }

                // 与 StatCard 标签风格一致（accent 圆点 + 灰字）
                Row {
                    x: 16
                    y: 14
                    spacing: 8

                    Rectangle {
                        width: 8
                        height: 8
                        radius: 4
                        color: theme.secondary
                        anchors.verticalCenter: parent.verticalCenter
                    }
                    Label {
                        text: qsTr("打字动效")
                        color: theme.textDim
                        font.pixelSize: 13
                        anchors.verticalCenter: parent.verticalCenter
                    }
                }
            }
        }

        // 趣味换算卡片（M5 7.2，PRD 3.8.1，07 号文档 §2）：类比文案随
        // statsSaved 刷新；数据为 0 时隐藏。放大今日分布时同步收起（任务 6.5）。
        Rectangle {
            visible: funFacts.todayFunFact !== "" && !root.expanded
            width: parent.width
            height: factLabel.implicitHeight + 20
            radius: 12
            color: theme.surface
            border.color: theme.border

            Row {
                anchors.verticalCenter: parent.verticalCenter
                anchors.left: parent.left
                anchors.leftMargin: 16
                spacing: 10

                Image {
                    source: "qrc:/qml/icons/CursorFlow.png"
                    sourceSize: Qt.size(16, 16)
                    anchors.verticalCenter: parent.verticalCenter
                    opacity: 0.8
                }
                Label {
                    id: factLabel
                    width: 540
                    text: funFacts.todayFunFact
                    color: theme.text
                    font.pixelSize: 12
                    wrapMode: Text.WordWrap
                    anchors.verticalCenter: parent.verticalCenter
                }
            }
        }

        // 实时动态区（04 号文档 §2.1）：粒子轨迹（GIF 已移至"打字动效"卡片）
        Rectangle {
            width: parent.width
            height: root.expanded ? 0 : 120
            radius: 12
            color: theme.surface
            border.color: theme.border
            clip: true
            visible: height > 4

            Behavior on height {
                NumberAnimation { duration: 260; easing.type: Easing.InOutCubic }
            }

            Loader {
                anchors.fill: parent
                active: settings.animationsEnabled
                sourceComponent: ParticleTrail {}
            }

            Label {
                visible: !settings.animationsEnabled
                anchors.centerIn: parent
                text: qsTr("动效已关闭")
                color: theme.textDim
                font.pixelSize: 12
            }
        }

        // 今日 24 小时分布（04 号文档 §2.1 底部热力图；任务 6.5 可放大填满剩余区域）
        Rectangle {
            width: parent.width
            height: root.expanded
                    ? content.height - 30 - 14
                      - (errorBanner.visible ? errorBanner.height + 14 : 0)
                    : 120
            radius: 12
            color: theme.surface
            border.color: theme.border
            clip: true

            Behavior on height {
                NumberAnimation { duration: 260; easing.type: Easing.InOutCubic }
            }

            Label {
                x: 20
                y: 12
                text: qsTr("今日 24 小时分布")
                color: theme.textDim
                font.pixelSize: 12
                font.letterSpacing: 1
            }

            // 放大/缩小按钮（右上角，任务 6.5）
            Rectangle {
                anchors.right: parent.right
                anchors.rightMargin: 14
                anchors.top: parent.top
                anchors.topMargin: 8
                width: 26
                height: 26
                radius: 8
                color: expandBtn.containsMouse ? theme.border : "transparent"
                border.color: theme.border

                Label {
                    anchors.centerIn: parent
                    text: root.expanded ? "−" : "＋"
                    color: theme.text
                    font.pixelSize: 14
                }
                MouseArea {
                    id: expandBtn
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: root.expanded = !root.expanded
                }
            }

            // 缩小态：24 格热力图
            HeatmapGrid {
                x: 20
                y: 40
                width: parent.width - 40
                height: root.expanded ? 0 : 50
                opacity: root.expanded ? 0 : 1
                visible: height > 1
                hours: history.todayHourly

                Behavior on height {
                    NumberAnimation { duration: 220; easing.type: Easing.InOutCubic }
                }
                Behavior on opacity {
                    NumberAnimation { duration: 180 }
                }
            }

            // 放大态：逐小时柱状图
            HourlyBars {
                x: 20
                y: 40
                width: parent.width - 40
                height: root.expanded ? parent.height - 40 - 12 : 0
                opacity: root.expanded ? 1 : 0
                visible: height > 1
                hours: history.todayHourly

                Behavior on height {
                    NumberAnimation { duration: 220; easing.type: Easing.InOutCubic }
                }
                Behavior on opacity {
                    NumberAnimation { duration: 180 }
                }
            }
        }
    }

    // 常驻隐私徽标（06 号文档 §6 风险应对：用户误解键盘记录）
    Label {
        anchors.bottom: parent.bottom
        anchors.bottomMargin: 16
        anchors.horizontalCenter: parent.horizontalCenter
        text: qsTr("仅统计次数，不记录内容；数据仅保存在本地")
        color: theme.textDim
        font.pixelSize: 11
        opacity: 0.8
    }
}
