#pragma once

#include "ui/Screens/UIScreen.hpp"
#include "ui/Widgets/DisplayEditWidget.hpp"
#include "ui/Widgets/SelectableTextIcon.hpp"
#include "ui/Widgets/InputHints.hpp"
#include "ui/Widgets/GridOverlayWidget.hpp"
#include "ui/Widgets/CursorWidget.hpp"
#include <array>

enum class WidgetEditMode {
    NONE = 0,
    FOCUS,
    SELECT,
    CHANGE_TYPE,
    MOVE,
    RESIZE
};

class DisplayEditScreen : public UIScreen {
public:
    DisplayEditScreen (DataModel& model) : 
        UIScreen(model),
        gridWidthLabel{5,5,"Cols: "},
        gridWidth{gridWidthLabel.width() + 10,5,String(_cols)},

        gridHeightLabel{120,5,"Rows: "},
        gridHeight{gridHeightLabel.getX()+gridHeightLabel.width() + 5,5,String(_rows)},

        grid(32,3,2),
        cursor(0,0,32,32),
        backWidget{5,288,"Back",epd_bitmap_save},
        saveWidget{90,288,"Save",epd_bitmap_save} {
            backWidget.setOnPress([this] () {
                emitUIEvent(UIEventType::ChangeScreen, ScreenID::SettingsMenu);
            });
            saveWidget.setOnPress([this] () {
                if (validateLayout()) {
                    std::vector<DisplayItem> layout;
                    layout.reserve(_displays.size());
                    for (const DisplayItem& display : _displays)
                        layout.push_back(display);
                    this->model.layout().update( {layout, _rows, _cols} );
                    emitAppEvent({AppEventType::SaveLayout,0});
                }
                emitUIEvent(UIEventType::ChangeScreen, ScreenID::SettingsMenu);
            });
    }

    void onEnter() override {
        // Single-slot hint: the grid cursor is moved with the D-pad, the
        // center button toggles the focused cell. Placed right of the
        // Back/Save buttons, which occupy the bottom-left.
        hints.setHint(0, nullptr, "toggle");
        const auto& l = model.layout().get();
        _rows = constrain(l.rows, 2, 5);
        _cols = constrain(l.cols, 2, 5);
        _displays.clear();
        const size_t cellCount = static_cast<size_t>(_rows) * _cols;
        _displays.reserve(l.displays.size() < cellCount
                              ? l.displays.size()
                              : cellCount);
        mode = WidgetEditMode::NONE;
        subMode = WidgetSubMode::CHANGE_TYPE;
        selectedIdx = -1;
        
        for (const DisplayItem& disp : l.displays) {
            bool noIntersections = true;
            for (const DisplayItem& other : _displays) {
                noIntersections &= !disp.intersects(other);
            }
            if (noIntersections && disp.isValidGeometry() && disp.insideGrid(_cols, _rows)) {
                _displays.push_back(disp);
            }
        }

        update(0.0f);
    }

    void update(float dt) override {
        grid.setCols(_cols);
        grid.setRows(_rows);
        const size_t cellCount = static_cast<size_t>(_rows) * _cols;
        if (_displays.capacity() < cellCount) {
            _displays.reserve(cellCount);
        }

        if (_displayedRows != _rows) {
            gridHeight.setText(String(_rows));
            _displayedRows = _rows;
        }
        if (_displayedCols != _cols) {
            gridWidth.setText(String(_cols));
            _displayedCols = _cols;
        }

        _cursorX = constrain(_cursorX, 0, _cols - 1);
        _cursorY = constrain(_cursorY, 0, _rows - 1);
        grid.update();
        updateCursorPixelPos();

        gridWidth.setFocused(focusField == FocusField::Cols);
        gridHeight.setFocused(focusField == FocusField::Rows);
        grid.setFocused(focusField == FocusField::Grid);
        cursor.setVisible(focusField == FocusField::Grid && mode == WidgetEditMode::FOCUS);
        backWidget.setFocused(focusField == FocusField::Back);
        saveWidget.setFocused(focusField == FocusField::Save);
    }

    void handleInput(physIO input) override;

    void render() override {
        gridWidthLabel.render();
        gridWidth.render();
        gridHeightLabel.render();
        gridHeight.render();
        grid.render();

        for (size_t i = 0; i < _displays.size(); ++i) {
            const DisplayItem& display = _displays[i];
            DisplayEditWidget& widget = _displayWidgets[i];
            widget.setRenderBounds(
                grid.getX() + display.x0 * grid.colPitch(),
                grid.getY() + display.y0 * grid.rowPitch(),
                (display.x1 - display.x0) * grid.colPitch(),
                (display.y1 - display.y0) * grid.rowPitch());
            widget.setType(display.type);
            const bool selected = static_cast<int>(i) == selectedIdx;
            widget.setMode(selected ? subMode : WidgetSubMode::CHANGE_TYPE);
            widget.setMenu(selected && mode == WidgetEditMode::SELECT);
            widget.setInMode(
                selected && (mode == WidgetEditMode::CHANGE_TYPE ||
                             mode == WidgetEditMode::MOVE ||
                             mode == WidgetEditMode::RESIZE));
            widget.render();
        }

        // Redraw the focus highlight over the tiles: a tile sharing an edge
        // with the grid repaints the border with its own white frame.
        grid.renderBorder();

        cursor.render();

        backWidget.render();
        saveWidget.render();
        hints.render();
    }
    
private:
    static constexpr uint8_t MAX_ROWS = 5;
    static constexpr uint8_t MIN_ROWS = 2;
    static constexpr uint8_t MAX_COLS = 5;
    static constexpr uint8_t MIN_COLS = 2;
    static constexpr size_t MAX_DISPLAY_ITEMS =
        static_cast<size_t>(MAX_ROWS) * MAX_COLS;

    // Single-slot hint row (right of Back/Save, see onEnter).
    InputHintsWidget hints{170, 288, 1};
    std::array<DisplayEditWidget, MAX_DISPLAY_ITEMS> _displayWidgets;
    uint8_t _rows = 2, _cols = 2;
    uint8_t _displayedRows = 2, _displayedCols = 2;

    SelectableTextWidget gridWidthLabel;
    SelectableTextWidget gridWidth;
    SelectableTextWidget gridHeightLabel;
    SelectableTextWidget gridHeight;

    GridOverlayWidget grid;
    CursorWidget cursor;
    uint8_t _cursorX = 0, _cursorY = 0;

    SelectableTextIconWidget backWidget;
    SelectableTextIconWidget saveWidget;

    enum class FocusField { Cols, Rows, Grid, Back, Save };
    FocusField focusField = FocusField::Cols;

    std::vector<DisplayItem> _displays;

    WidgetEditMode mode = WidgetEditMode::NONE;
    WidgetSubMode subMode = WidgetSubMode::CHANGE_TYPE;

    int selectedIdx = -1;

    bool anySelected() {
        return  gridWidth.isSelected() ||
                gridHeight.isSelected() ||
                grid.isSelected() ||
                saveWidget.isSelected();
    }

    bool isEdgeClear(const DisplayItem& target, Edge edge);
    bool edgeAtBoundary(const DisplayItem& target, Edge edge);
    bool upClear(const DisplayItem& target);
    bool downClear(const DisplayItem& target);
    bool leftClear(const DisplayItem& target);
    bool rightClear(const DisplayItem& target);

    void moveFocusUp();
    void moveFocusDown();
    void moveFocusLeft();
    void moveFocusRight();

    // cursor movement — skips over a widget's full footprint in one step
    bool cursorUp();
    bool cursorDown();
    void cursorLeft();
    void cursorRight();
    void updateCursorPixelPos();

    int itemAt(uint8_t x, uint8_t y);
    int itemAtCursor();
    void createItemAtCursor();
    void deleteSelected();

    bool validateLayout();
    void returnToSelectMenu();
};