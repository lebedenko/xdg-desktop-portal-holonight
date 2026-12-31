pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as Controls
import Holonight.Core
import Holonight.Controls
import Holonight.FileBrowser.Preview
import HolonightPortal.Private

HnApplicationWindow {
    id: root
    required property AppChooser controller
    readonly property bool narrow: width < 740
    readonly property real gap: HnMetrics.internalSpacing(HnControlSize.Normal)
    readonly property real inset: HnMetrics.horizontalPadding(HnControlSize.Normal) + gap
    readonly property string fallbackIcon: "qrc:/qt/qml/Holonight/Controls/assets/generic-file.svg"
    title: qsTr("Open With")
    flags: Qt.Dialog
    width: Math.min(1040, Screen.desktopAvailableWidth - 32)
    height: Math.min(740, Screen.desktopAvailableHeight - 32)
    minimumWidth: 320
    minimumHeight: 280
    onClosing: controller.cancel()

    Shortcut {
        sequence: "Escape"
        onActivated: root.controller.cancel()
    }
    Shortcut {
        sequence: "Ctrl+F"
        onActivated: {
            search.forceActiveFocus(Qt.ShortcutFocusReason);
            search.selectAll();
        }
    }
    readonly property string selectedId: controller.selected
    onSelectedIdChanged: always.checked = false

    component AppSection: Column {
        id: section
        required property bool modelData
        readonly property var apps: listing.model.filter(app => app.recommended === modelData)
        readonly property int offset: modelData ? 0 : listing.count - apps.length
        function itemAt(index: int): Item {
            return entries.itemAt(index);
        }
        visible: apps.length > 0
        width: sections.width
        spacing: root.gap
        Controls.Label {
            text: section.modelData ? qsTr("Recommended") : qsTr("Other applications")
            color: HoloniightPalette.textSecondary
        }
        HnSurfaceFrame {
            id: frame
            objectName: "appSection"
            surfaceRole: HnSurfaceRole.Control
            borderColor: HoloniightPalette.borderSubtle
            width: section.width
            height: rows.height + 2 * borderWidth
            Column {
                id: rows
                x: frame.borderWidth
                y: frame.borderWidth
                Repeater {
                    id: entries
                    model: section.apps
                    delegate: HnListDelegate {
                        id: row
                        required property int index
                        required property var modelData
                        readonly property int position: section.offset + index
                        objectName: "appRow"
                        dividerVisible: !keyboardCursor && index + 1 < section.apps.length
                        width: frame.width - 2 * frame.borderWidth
                        leftPadding: root.inset
                        rightPadding: root.inset
                        topPadding: root.gap + root.gap / 2
                        bottomPadding: topPadding
                        focusPolicy: Qt.NoFocus
                        currentItemSelects: false
                        highlighted: root.controller.selected === row.modelData.appId
                        keyboardCursor: row.position === listing.currentIndex && listing.activeFocus && listing.HnInputInteraction.keyboardInput
                        title: row.modelData.name
                        subtitle: row.modelData.description
                        subtitlePresentation: HnListDelegate.SingleLine
                        trailingContent: row.modelData.isDefault ? badge : null
                        Component {
                            id: badge
                            HnSurfaceFrame {
                                implicitWidth: badgeLabel.implicitWidth + root.inset
                                implicitHeight: badgeLabel.implicitHeight + root.inset / 2
                                fillColor: row.highlighted ? HoloniightPalette.primary : HoloniightPalette.surface
                                borderColor: row.secondaryForeground
                                Controls.Label {
                                    id: badgeLabel
                                    anchors.centerIn: parent
                                    text: qsTr("Default")
                                    color: row.contentForeground
                                }
                            }
                        }
                        leadingContentAlignment: Qt.AlignVCenter
                        leadingContent: HnIcon {
                            id: appIcon
                            size: 36
                            rendering: HnIcon.Original
                            readonly property string iconName: row.modelData.icon
                            property string failedIcon
                            onHasErrorChanged: {
                                if (hasError)
                                    Qt.callLater(() => failedIcon = iconName);
                            }
                            source: !iconName || failedIcon === iconName ? root.fallbackIcon : row.modelData.icon.startsWith("/") ? "file://" + row.modelData.icon : "image://icon/" + row.modelData.icon + "?revision=" + HnAppearance.revision + "&logicalSize=" + size
                        }
                        onClicked: {
                            listing.currentIndex = row.position;
                            listing.forceActiveFocus(Qt.MouseFocusReason);
                            root.controller.select(row.modelData.appId);
                        }
                        onDoubleClicked: listing.activate()
                    }
                }
            }
        }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: root.narrow ? root.gap : root.inset
        spacing: root.narrow ? root.gap : root.inset
        RowLayout {
            Layout.fillWidth: true
            spacing: root.inset
            HnIcon {
                id: headerIcon
                Layout.leftMargin: root.narrow ? 0 : root.gap
                objectName: "appHeaderIcon"
                size: root.narrow ? HnMetrics.controlHeight(HnControlSize.Normal) : HnMetrics.controlHeight(HnControlSize.Normal) + root.gap * 2
                source: "image://icon/holonight-shell?revision=" + HnAppearance.revision + "&logicalSize=" + size
                rendering: HnIcon.Original
            }
            ColumnLayout {
                spacing: root.gap / 2
                Layout.fillWidth: true
                Controls.Label {
                    text: root.title
                    font.bold: true
                    font.pointSize: HolonightTheme.bodySize * 1.5
                }
                Controls.Label {
                    visible: !root.narrow
                    text: qsTr("Choose an application to open this file.")
                    color: HoloniightPalette.textSecondary
                }
            }
            Item {
                Layout.fillWidth: true
            }
            HnIconButton {
                objectName: "appClose"
                icon.name: "window-close"
                Accessible.name: qsTr("Close")
                onClicked: root.controller.cancel()
            }
        }
        HnSeparator {
            Layout.fillWidth: true
        }

        Flickable {
            id: body
            objectName: "appContent"
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumHeight: 0
            clip: true
            contentWidth: width
            contentHeight: content.height
            boundsBehavior: Flickable.StopAtBounds
            Controls.ScrollBar.vertical: Controls.ScrollBar {}

            GridLayout {
                id: content
                width: body.width
                height: Math.max(body.height, implicitHeight)
                columns: root.narrow ? 1 : 2
                columnSpacing: root.inset + root.gap
                rowSpacing: root.inset

                HnSurfaceFrame {
                    id: card
                    objectName: "appPreview"
                    surfaceRole: HnSurfaceRole.Card
                    Layout.fillWidth: root.narrow
                    Layout.preferredWidth: root.narrow ? body.width : Math.min(300, body.width * 0.34)
                    Layout.minimumWidth: 0
                    Layout.preferredHeight: facts.implicitHeight + root.inset * 2
                    Layout.fillHeight: !root.narrow
                    Layout.alignment: Qt.AlignTop
                    ColumnLayout {
                        id: facts
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.top: parent.top
                        anchors.margins: root.inset
                        spacing: root.gap
                        Item {
                            id: artwork
                            readonly property int iconSize: Math.floor(Math.min(width, height))
                            Layout.fillWidth: true
                            Layout.preferredHeight: root.narrow ? 120 : width * 0.78
                            function requestSize(): void {
                                root.controller.preview.setRequestedSize(PreviewService.PreviewConsumer.Pane, Qt.size(width * root.devicePixelRatio, height * root.devicePixelRatio));
                            }
                            onWidthChanged: requestSize()
                            onHeightChanged: requestSize()
                            PreviewImageItem {
                                objectName: "appPreviewImage"
                                anchors.fill: parent
                                visible: root.controller.preview.hasImage
                                image: root.controller.preview.image
                                radius: HnAppearance.roundedRadius(HnSurfaceRole.Card, width, height, HnAppearance.revision)
                            }
                            Image {
                                id: fileIcon
                                objectName: "appFileIcon"
                                anchors.centerIn: parent
                                width: artwork.iconSize
                                height: width
                                visible: !root.controller.preview.hasImage && status === Image.Ready
                                fillMode: Image.PreserveAspectFit
                                sourceSize: Qt.size(artwork.iconSize, artwork.iconSize)
                                source: root.controller.preview.hasImage || artwork.iconSize <= 0 ? "" : "image://icon/" + root.controller.details.iconName + "?revision=" + HnAppearance.revision + "&logicalSize=" + artwork.iconSize
                            }
                            HnIcon {
                                objectName: "appFallbackIcon"
                                anchors.centerIn: parent
                                size: artwork.iconSize
                                visible: !root.controller.preview.hasImage && fileIcon.status === Image.Error
                                source: visible ? root.fallbackIcon : ""
                                normalColor: HoloniightPalette.textSecondary
                            }
                        }
                        Controls.Label {
                            Layout.fillWidth: true
                            textFormat: Text.PlainText
                            Layout.topMargin: root.gap
                            text: root.controller.details.name || ""
                            elide: Text.ElideMiddle
                            font.bold: true
                        }
                        Controls.Label {
                            Layout.fillWidth: true
                            text: root.controller.details.description || root.controller.preview.mimeTypeDescription
                            color: HoloniightPalette.textSecondary
                            visible: text.length > 0
                            elide: Text.ElideRight
                        }
                        Repeater {
                            model: [[qsTr("Size"), root.controller.details.size], [qsTr("Dimensions"), root.controller.preview.sourcePixelSize.width > 0 ? root.controller.preview.sourcePixelSize.width + " × " + root.controller.preview.sourcePixelSize.height : ""], [qsTr("Location"), root.controller.details.location], [qsTr("Modified"), root.controller.details.modified], [qsTr("Type"), root.controller.details.type || root.controller.preview.mimeType], [qsTr("Opens with"), root.controller.details.handler]]
                            delegate: RowLayout {
                                id: fact
                                required property var modelData
                                visible: !!modelData[1]
                                Layout.fillWidth: true
                                Controls.Label {
                                    Layout.preferredWidth: facts.width * 0.4
                                    text: fact.modelData[0]
                                    color: HoloniightPalette.textSecondary
                                    elide: Text.ElideRight
                                }
                                Controls.Label {
                                    Layout.fillWidth: true
                                    textFormat: Text.PlainText
                                    text: fact.modelData[1] || ""
                                    elide: Text.ElideMiddle
                                }
                            }
                        }
                    }
                }
                ColumnLayout {
                    Layout.fillWidth: true
                    Layout.fillHeight: !root.narrow
                    Layout.alignment: Qt.AlignTop
                    spacing: root.inset
                    RowLayout {
                        spacing: root.inset
                        HnSearchField {
                            id: search
                            objectName: "appSearch"
                            Layout.fillWidth: true
                            placeholderText: qsTr("Search applications…")
                            onTextChanged: root.controller.filter(text, group.currentIndex)
                            onActiveFocusChanged: {
                                if (activeFocus && root.narrow)
                                    body.contentY = Math.min(card.height + root.inset, content.height - body.height);
                            }
                            Keys.onDownPressed: listing.forceActiveFocus(Qt.TabFocusReason)
                            onAccepted: listing.activate()
                        }
                        Controls.ComboBox {
                            id: group
                            Layout.maximumWidth: body.width * 0.44
                            model: [qsTr("All applications"), qsTr("Recommended"), qsTr("Other")]
                            onActivated: root.controller.filter(search.text, currentIndex)
                        }
                    }
                    Flickable {
                        id: listing
                        objectName: "appList"
                        Layout.fillWidth: true
                        Layout.fillHeight: !root.narrow
                        Layout.preferredHeight: root.narrow ? 320 : 220
                        clip: true
                        focus: true
                        activeFocusOnTab: true
                        contentWidth: width
                        contentHeight: sections.height
                        boundsBehavior: Flickable.StopAtBounds
                        readonly property var model: root.controller.rows
                        readonly property int count: model.length
                        property int currentIndex: -1
                        function moveCursor(step: int): void {
                            if (count === 0)
                                return;
                            currentIndex = Math.max(0, Math.min(count - 1, currentIndex + step));
                            revealCursor();
                        }
                        function revealCursor(): void {
                            if (currentIndex < 0 || groups.count < 2)
                                return;
                            const first = groups.itemAt(0) as AppSection;
                            const section = currentIndex < first.apps.length ? first : (groups.itemAt(1) as AppSection);
                            const row = section.itemAt(currentIndex - section.offset);
                            if (!row)
                                return;
                            const top = row.mapToItem(sections, 0, 0).y;
                            contentY = Math.max(0, Math.min(top, Math.max(contentY, top + row.height - height)));
                        }
                        Keys.onUpPressed: moveCursor(-1)
                        Keys.onDownPressed: moveCursor(1)
                        Controls.ScrollBar.vertical: Controls.ScrollBar {}
                        function activate(): void {
                            if (currentIndex >= 0 && currentIndex < count) {
                                root.controller.select(root.controller.rows[currentIndex].appId);
                                root.controller.open(always.checked);
                            }
                        }
                        onModelChanged: {
                            currentIndex = model.length > 0 ? 0 : -1;
                            for (let i = 0; i < model.length; ++i) {
                                if (model[i].appId === root.controller.selected)
                                    currentIndex = i;
                            }
                            Qt.callLater(revealCursor);
                        }
                        onActiveFocusChanged: {
                            if (activeFocus && root.narrow)
                                body.contentY = Math.max(0, content.height - body.height);
                        }
                        Keys.onReturnPressed: activate()
                        Keys.onEnterPressed: activate()
                        Keys.onSpacePressed: {
                            if (currentIndex >= 0)
                                root.controller.select(root.controller.rows[currentIndex].appId);
                        }
                        Column {
                            id: sections
                            width: listing.width
                            spacing: root.inset
                            Repeater {
                                id: groups
                                model: [true, false]
                                delegate: AppSection {}
                            }
                        }
                    }
                    Controls.Label {
                        visible: listing.count === 0
                        text: qsTr("No matching applications")
                    }
                }
            }
        }
        Controls.Label {
            Layout.fillWidth: true
            visible: text.length > 0
            text: root.controller.error
            wrapMode: Text.WordWrap
            color: HoloniightPalette.error
        }
        GridLayout {
            Layout.fillWidth: true
            columns: width >= always.implicitWidth + actions.implicitWidth + columnSpacing ? 2 : 1
            columnSpacing: root.inset
            rowSpacing: root.gap
            Controls.CheckBox {
                id: always
                Layout.alignment: Qt.AlignVCenter
                objectName: "alwaysUse"
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                text: qsTr("Always use this application")
                enabled: root.controller.canPersist
                onEnabledChanged: if (!enabled)
                    checked = false
            }
            RowLayout {
                id: actions
                Layout.alignment: Qt.AlignRight | Qt.AlignVCenter
                spacing: root.inset
                Controls.Button {
                    Layout.minimumWidth: root.narrow ? implicitWidth : HnMetrics.controlHeight(HnControlSize.Normal) * 3
                    text: qsTr("Cancel")
                    onClicked: root.controller.cancel()
                }
                Controls.Button {
                    objectName: "openApp"
                    Layout.minimumWidth: root.narrow ? implicitWidth : HnMetrics.controlHeight(HnControlSize.Normal) * 3
                    text: qsTr("Open")
                    highlighted: true
                    enabled: root.controller.canOpen
                    onClicked: root.controller.open(always.checked)
                }
            }
        }
    }
}
