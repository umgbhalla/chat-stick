#pragma once

#include "Theme.h"
#include <Arduino.h>

/**
 * @brief High-level application states shown by the UI and controller.
 */
enum class AppState {
  /// Establishing device services and network connectivity.
  Connecting,

  /// Idle and ready for push-to-talk input.
  Ready,

  /// Recording microphone audio for the current turn.
  Recording,

  /// Waiting for the remote model to respond.
  Thinking,

  /// Playing back assistant audio.
  Playing,

  /// Waiting for user confirmation before factory reset.
  ConfirmReset,

  /// Showing an error state that needs attention or retry.
  Error,

  /// Showing a local timer alarm that can be dismissed with either button.
  Alarm,
};

/// Maximum number of menu rows rendered at once.
constexpr int MAX_MENU_VISIBLE_ITEMS = 4;

/**
 * @brief Complete UI snapshot consumed by TextDisplay::render().
 */
struct DisplayState {
  /// Current top-level application state.
  AppState appState = AppState::Connecting;

  /// Active visual theme selected by the user.
  ThemeId theme = ThemeId::Plain;

  /// Semantic emphasis used by renderers to select an accessible color.
  UiSeverity severity = UiSeverity::Normal;

  /// Left-aligned header text.
  String headerLeft;

  /// Right-aligned header text.
  String headerRight;

  /// Main body text content.
  String bodyText;

  /// Left-aligned footer text.
  String footerLeft;

  /// Right-aligned footer text.
  String footerRight;

  /// Whether body text should be rendered dimmed.
  bool bodyDim = false;

  /// How many trailing body characters are still fading in from a live reveal.
  int bodyFadeChars = 0;

  /// Whether the menu overlay is currently visible.
  bool showMenu = false;

  /// Visible menu item labels.
  String menuItems[MAX_MENU_VISIBLE_ITEMS];

  /// Number of valid menu entries in menuItems.
  int menuItemCount = 0;

  /// Index of the selected menu item within the visible page.
  int menuSelectedIndex = 0;

  /// Whether there are menu items above the current visible page.
  bool menuHasMoreAbove = false;

  /// Whether there are menu items below the current visible page.
  bool menuHasMoreBelow = false;

  /// Current body page index.
  int pageIndex = 0;

  /// Total number of available body pages.
  int pageCount = 1;

  /// Whether page 0 is occupied by a stored image before bodyText pages.
  bool imagePresent = false;

  /// Whether TextDisplay should render the timer alarm screen.
  bool alarmActive = false;

  /// Alarm title shown on the dedicated alarm screen.
  String alarmTitle;

  /// Optional alarm detail line, usually a comma-separated timer name list.
  String alarmDetail;
};
