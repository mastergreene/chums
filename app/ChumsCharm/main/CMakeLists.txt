# The sprites are tools/charm-sprites.mjs's; each is linked in as _binary_<name>_png_start/_end (ui.c).
idf_component_register(
    SRCS "main.c" "board.c" "hub.c" "ui.c"
    INCLUDE_DIRS "."
    EMBED_FILES "sprites/idle.png" "sprites/blink.png" "sprites/listening.png" "sprites/thinking.png"
                "sprites/talk_open.png" "sprites/talk_shut.png" "sprites/alert.png" "sprites/approval.png"
                "sprites/basic.png" "sprites/bubble.png")
if(NOT EXISTS "${CMAKE_CURRENT_LIST_DIR}/charm_config.h")
    message(FATAL_ERROR "app/ChumsCharm/main/charm_config.h is missing: run tools/gen-charm-config.sh first (README.md)")
endif()
