pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import DataLogger.Core
import LoggerKit.Theme
import LoggerKit.Components

Rectangle {
    id: monitorRoot
    color: "transparent"
    signal calibrationRequested(int sensorId, string sensorName, string sensorUnit)

    function openCalibration(sensorId, sensorName, sensorUnit) {
        if (AuthService.canCalibrate)
            calibrationDialog.open(sensorId, sensorName, sensorUnit)
    }

    onVisibleChanged: {
        if (!visible)
            calibrationDialog.closePanel()
    }

    Connections {
        target: AuthService
        function onSessionChanged() {
            if (!AuthService.canCalibrate)
                calibrationDialog.closePanel()
        }
    }

    // ── Local readability scale (kiosk 7" 1024×600) ──
    // Cố ý không sửa token AppTypography trong kit (submodule dùng chung
    // với central_logger) — mọi cỡ chữ phóng to nằm cục bộ ở màn này.
    readonly property int fsName: 28        // tên sensor (grid + list)
    readonly property int fsValueList: 32   // value cột list
    readonly property int fsUnit: 24        // đơn vị (grid + list)
    readonly property int fsBadge: 20       // badge status/alarm
    readonly property int fsPill: 18        // pill DI/DO
    readonly property int rowHList: 92      // chiều cao dòng list
    readonly property int cardHGrid: 172    // chiều cao card grid (3 hàng = 516,
                                            // vừa viewport kiosk ~535 cùng margins)

    ColumnLayout {
        anchors.fill: parent
        spacing: AppTheme.spacingSM

        // ── Sensor Cards Grid (centered) ─────────────────────────────
        GridView {
            id: sensorGrid
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            model: MonitorModel
            visible: count > 0 && SettingsController.monitorViewMode === "grid"

            // Padding lives on the scroll content (Flickable margins): it only
            // appears before the first row / after the last row, and scrolls with
            // the content — no rigid dead-band around the viewport.
            // Ngang giữ 16 để card không dính viền; dọc thu gọn (trên 4,
            // dưới 12) để 9 card lọt kiosk 1024x600, đáy thoáng không chạm viền.
            readonly property int hMargin: AppTheme.spacingM
            readonly property int vTopMargin: AppTheme.spacingXS
            readonly property int vBottomMargin: AppTheme.spacingSM
            leftMargin: hMargin
            rightMargin: hMargin
            topMargin: vTopMargin
            bottomMargin: vBottomMargin

            // Responsive grid: stretch cells to fill the available width (no centering gap).
            readonly property int minCellWidth: 240
            readonly property int columns: Math.max(1, Math.floor((width - 2 * hMargin) / minCellWidth))
            cellWidth: Math.floor((width - 2 * hMargin) / columns)
            cellHeight: monitorRoot.cardHGrid

            delegate: Item {
                id: card
                implicitWidth: sensorGrid.cellWidth
                implicitHeight: sensorGrid.cellHeight

                visible: card.isAnalog || SettingsController.monitorShowDigitalIO

                required property string status
                required property string statusLabel
                required property string value
                required property string unit
                required property bool   isAlarm
                required property string alarmType
                required property string sensorType
                required property string displayName
                required property int    sensorId
                required property var    diStates  // QVariantList of {label, color}

                readonly property bool isAnalog: card.sensorType === "ANALOG"
                readonly property string topDiLabel: card.diStates?.[0]?.label ?? ""

                SensorValueCard {
                    id: valueCard
                    anchors.fill: parent
                    anchors.margins: 6
                    compact: false
                    name: card.displayName
                    unit: card.unit
                    value: card.value
                    sensorType: card.sensorType
                    valid: card.isAnalog ? card.value !== "" && card.value !== "—"
                                         : card.value === "0" || card.value === "1"
                    digitalOn: card.value === "1"
                    statusText: card.isAnalog ? card.statusLabel : ""
                    statusColor: card.status === "00" ? AppColors.success
                        : card.status === "02" ? AppColors.error
                        : (card.status === "01" || card.status === "03") ? AppColors.warning
                        : AppColors.outlineVariant
                    valueColor: card.isAlarm || card.status === "02"
                        ? AppColors.error : AppColors.primaryText
                    frameWidth: card.isAnalog && card.topDiLabel.length > 0
                        ? (card.topDiLabel === "Error" || card.topDiLabel === "Maintenance" ? 3 : 2)
                        : (valueCard.digitalActive ? 2 : 1)
                    alarmText: !card.isAlarm || !card.isAnalog ? ""
                        : card.alarmType === "min" ? qsTr("▼ MIN")
                        : card.alarmType === "max" ? qsTr("▲ MAX") : qsTr("ALARM")
                    footerAction: card.isAnalog ? calibrationAction : null
                }

                Component {
                    id: calibrationAction
                    AppButton {
                        text: qsTr("Calibrate")
                        kind: AppButton.Neutral
                        implicitHeight: 36
                        topInset: 0
                        bottomInset: 0
                        leftPadding: 10
                        rightPadding: 10
                        font.pixelSize: 15
                        onClicked: monitorRoot.calibrationRequested(card.sensorId,
                                                                    card.displayName,
                                                                    card.unit)
                    }
                }
            }
        }

        // Bridge MonitorModel (list) sang TableView: cùng AppTableView + colWidths
        // với Sensors/Attach/History nên header/cell luôn thẳng hàng.
        MonitorTableModel {
            id: monitorTableModel
            sourceModel: MonitorModel
            showDigitalIO: SettingsController.monitorShowDigitalIO
        }

        AppTableView {
            id: monitorTable
            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: SettingsController.monitorViewMode === "list"
            model: monitorTableModel
            hasData: monitorTableModel.count > 0
            colWeights: [0.35, 0.26, 0.15, 0.24]
            colMinimums: [120, 70, 50, 160]
            headerAlignRight: function(col) { return col === 1 }
            headerAlignCenter: function(col) { return col === 2 || col === 3 }
            emptyMessage: qsTr("No active sensors.\nOpen Settings to add sensors, then press Start monitoring.")
            emptyIconName: "chip"

            delegate: Rectangle {
                id: monCell
                required property int row
                required property int column
                required property string displayName
                required property string value
                required property string unit
                required property string sensorType
                required property int sensorId
                required property bool isAlarm
                required property string alarmType
                required property var diStates
                required property string statusCode
                required property string statusLabel

                readonly property bool isAnalog: monCell.sensorType === "ANALOG"
                readonly property bool isDI: monCell.sensorType === "DI"
                readonly property bool isDO: monCell.sensorType === "DO"
                readonly property bool isOn: monCell.value === "1"
                readonly property bool digitalKnown: monCell.value === "0" || monCell.value === "1"
                // Guard: diStates có thể rỗng/undefined lúc model khởi tạo
                readonly property var topStatus: monCell.diStates && monCell.diStates.length > 0 ? monCell.diStates[0] : null
                readonly property bool hasStatus: monCell.topStatus !== null
                readonly property color stateColor: {
                    if (monCell.isAnalog) {
                        if (monCell.statusCode === "00") return AppColors.success
                        if (monCell.statusCode === "02") return AppColors.error
                        if (monCell.statusCode === "01" || monCell.statusCode === "03") return AppColors.warning
                        return AppColors.outlineVariant
                    }
                    if (monCell.isDI && monCell.isOn)
                        return IoColors.diActive
                    if (monCell.isDO && monCell.isOn)
                        return IoColors.doActive
                    return AppColors.outlineVariant
                }

                implicitHeight: monitorRoot.rowHList
                color: "transparent"

                TableCellBackground { cellHovered: false }

                // ── Cột Sensor: pill DI/DO + tên ──
                Row {
                    visible: monCell.column === 0
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.leftMargin: 16
                    anchors.rightMargin: 8
                    anchors.verticalCenter: parent.verticalCenter
                    spacing: 8
                    Rectangle {
                        visible: !monCell.isAnalog
                        width: 40; height: 26; radius: AppTheme.radiusTiny
                        anchors.verticalCenter: parent.verticalCenter
                        color: monCell.isDI ? IoColors.diStrong : IoColors.doStrong
                        Label {
                            anchors.centerIn: parent
                            text: monCell.isDI ? qsTr("DI") : qsTr("DO")
                            color: AppColors.onPrimary
                            font.bold: true
                            font.pixelSize: monitorRoot.fsPill
                        }
                    }
                    Label {
                        width: Math.max(0, parent.width - (monCell.isAnalog ? 0 : 48)
                                        - (monCell.isAnalog ? 56 : 0) - 24)
                        anchors.verticalCenter: parent.verticalCenter
                        text: monCell.displayName
                        color: AppColors.primaryText
                        font.family: AppTypography.titleSmall.family
                        font.pixelSize: monitorRoot.fsName
                        font.bold: true
                        elide: Text.ElideRight
                    }
                    AppButton {
                        visible: monCell.isAnalog
                        iconName: "pencil"
                        iconOnly: true
                        tooltipText: qsTr("Calibrate")
                        Accessible.name: qsTr("Calibrate %1").arg(monCell.displayName)
                        anchors.verticalCenter: parent.verticalCenter
                        onClicked: monitorRoot.calibrationRequested(monCell.sensorId,
                                                                    monCell.displayName,
                                                                    monCell.unit)
                    }
                }

                // ── Cột Value ──
                Label {
                    visible: monCell.column === 1
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.leftMargin: 8
                    anchors.rightMargin: 8
                    anchors.verticalCenter: parent.verticalCenter
                    text: monCell.isAnalog ? monCell.value
                        : (!monCell.digitalKnown ? qsTr("—") : (monCell.isOn ? qsTr("ON") : qsTr("OFF")))
                    color: monCell.isAlarm ? AppColors.error : AppColors.primaryText
                    font.family: monCell.isAnalog ? AppTypography.monoFamily : AppTypography.titleSmall.family
                    font.pixelSize: monitorRoot.fsValueList
                    font.weight: Font.DemiBold
                    horizontalAlignment: Text.AlignRight
                    elide: Text.ElideRight
                }

                // ── Cột Unit ──
                Label {
                    visible: monCell.column === 2
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.leftMargin: 4
                    anchors.rightMargin: 4
                    anchors.verticalCenter: parent.verticalCenter
                    text: monCell.isAnalog ? monCell.unit : ""
                    color: AppColors.onSurfaceVariant
                    font.pixelSize: monitorRoot.fsUnit
                    font.bold: true
                    horizontalAlignment: Text.AlignHCenter
                    elide: Text.ElideRight
                }

                // ── Cột Status: 2 badge co theo text (trạng thái + trigger/alarm) ──
                Row {
                    visible: monCell.column === 3
                    anchors.centerIn: parent
                    spacing: 4
                    Rectangle {
                        implicitWidth: Math.min(statusLabel.implicitWidth + 16, 150)
                        implicitHeight: 36
                        radius: AppTheme.radiusTiny
                        color: monCell.isAlarm ? AppColors.error : AppColors.withAlpha(monCell.stateColor, 0.2)
                        Label {
                            id: statusLabel
                            anchors.centerIn: parent
                            width: parent.width - 8
                            text: monCell.isAnalog ? monCell.statusLabel
                                : ((monCell.isDI || monCell.isDO)
                                   ? (!monCell.digitalKnown ? qsTr("Unknown") : (monCell.isOn ? qsTr("Active") : qsTr("Inactive")))
                                   : qsTr("No status"))
                            color: monCell.isAlarm ? AppColors.onPrimary : monCell.stateColor
                            font.pixelSize: monitorRoot.fsBadge
                            font.bold: true
                            horizontalAlignment: Text.AlignHCenter
                            elide: Text.ElideRight
                        }
                    }
                    Rectangle {
                        visible: monCell.isAnalog && monCell.isAlarm
                        implicitWidth: Math.min(triggerLabel.implicitWidth + 16, 150)
                        implicitHeight: 36
                        radius: AppTheme.radiusTiny
                        color: AppColors.error
                        Label {
                            id: triggerLabel
                            anchors.centerIn: parent
                            width: parent.width - 8
                            text: monCell.alarmType === "min" ? qsTr("MIN alarm") : qsTr("MAX alarm")
                            color: AppColors.onPrimary
                            font.pixelSize: monitorRoot.fsBadge
                            font.bold: true
                            horizontalAlignment: Text.AlignHCenter
                            elide: Text.ElideRight
                        }
                    }
                }
            }
        }

        EmptyStatePlaceholder {
            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: SettingsController.monitorViewMode === "grid" && sensorGrid.count === 0
            message: "No active sensors.\nOpen Settings to add sensors, then press Start monitoring."
            iconName: "chip"
        }
    }

    // Overlay hiệu chuẩn 2..N điểm (operator/admin) — mở từ nút trên thẻ analog.
    CalibrationDialog {
        id: calibrationDialog
    }
}
