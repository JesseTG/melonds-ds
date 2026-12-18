"""
Video views: letting the frontend arrange the emulated screens itself.

A frontend that presents views takes each screen out of the frame
and lays it out, shades it, and shows it to each eye on its own.
The core packs its frame for that and says where the screens are
with ``RETRO_ENVIRONMENT_SET_VIDEO_VIEWS``,
after asking whether the frontend would use that
with ``RETRO_ENVIRONMENT_GET_VIDEO_VIEWS_STATUS``.
libretro.py's video drivers answer and validate both calls.
"""

from __future__ import annotations

import itertools
from collections.abc import Callable, Mapping
from ctypes import c_bool, c_int, c_void_p
from pathlib import Path
from typing import Any, override

import pytest
from libretro import (
    Content,
    EnvironmentCall,
    JoypadState,
    MultiVideoDriver,
    Pointer,
    Rotation,
    Session,
    SubsystemContent,
    TempDirPathDriver,
    VideoViewsDriver,
    VideoViewsStatus,
    retro_video_view,
    retro_video_views,
)
from libretro.ctypes import TypedFunctionPointer

from melondsds.video import TrackingVideoDriver

#: A factory for un-entered sessions whose frontend may present video views.
type ViewsSessionFactory = Callable[..., ViewsSession]

#: The size of one emulated screen at the native resolution.
W, H = 256, 192

#: What a frontend that knows the call, but wouldn't lay out views right now, answers.
NOT_PRESENTING = VideoViewsStatus(0)

#: What a frontend in its 2D mode answers.
FLAT = VideoViewsStatus.PRESENTS

#: What a frontend in one of its stereo 3D modes answers.
STEREO = VideoViewsStatus.PRESENTS | VideoViewsStatus.STEREO

#: What a frontend showing a headset answers.
HEADSET = VideoViewsStatus.PRESENTS | VideoViewsStatus.STEREO | VideoViewsStatus.HMD

#: The options that shape the core's own layouts,
#: which do nothing while the frontend arranges the screens.
OWN_LAYOUT_OPTIONS = (
    "melonds_hybrid_ratio",
    "melonds_hybrid_small_screen",
    "melonds_opengl_filtering",
    "melonds_screen_gap",
    "melonds_secondary_screen_scale",
    "melonds_secondary_screen_filtering",
)


class ViewsSession(Session):
    """
    A session that lets libretro.py answer the video views calls
    while counting queries, accepted maps, and rejected maps.
    """

    def __init__(self, *args: Any, **kwargs: Any) -> None:
        """Accept the same arguments as :class:`~libretro.Session`."""
        super().__init__(*args, **kwargs)

        #: Every map the frontend accepted, in order.
        self.accepted_maps: list[tuple[retro_video_view, ...]] = []

        #: How many maps the frontend turned down.
        self.rejected_maps = 0

        #: How many times the core asked for the status.
        self.status_queries = 0

    @override
    def environment(self, cmd: int, data: c_void_p) -> bool:
        result = super().environment(cmd, data)
        if cmd == EnvironmentCall.GET_VIDEO_VIEWS_STATUS:
            self.status_queries += 1
        elif cmd == EnvironmentCall.SET_VIDEO_VIEWS:
            if result:
                assert isinstance(self.video, VideoViewsDriver)
                self.accepted_maps.append(_views_of(self.video.views))
            else:
                self.rejected_maps += 1

        return result


@pytest.fixture
def views_session(
    core_path: str,
    path_driver: TempDirPathDriver,
    staged_system_files: Mapping[str, Path],  # noqa: ARG001
) -> ViewsSessionFactory:
    """Return a factory like the ``session`` fixture's, with a video driver's view status set."""

    def make(
        game: Content | SubsystemContent | None = None,
        /,
        *,
        view_status: VideoViewsStatus | None = NOT_PRESENTING,
        video: VideoViewsDriver | None = None,
        **kwargs: Any,
    ) -> ViewsSession:
        kwargs.setdefault("path", path_driver)
        driver = MultiVideoDriver() if video is None else video
        driver.view_status = view_status
        return ViewsSession(core_path, game, video=driver, **kwargs)

    return make


def _top(x: int, y: int, screen: int, scale: int = 1) -> retro_video_view:
    """Return the top screen's view at the given position, in native pixels."""
    return retro_video_view(x * scale, y * scale, W * scale, H * scale, screen)


#: The bottom screen's view looks just like the top screen's; only the name differs.
_bottom = _top


def _views_of(views: retro_video_views | None) -> tuple[retro_video_view, ...]:
    """Return the views in ``views`` as a tuple, or an empty tuple if none are active."""
    if views is None or not views.num_views:
        return ()

    assert views.flags == 0
    assert views.views is not None
    return tuple(views.views[: views.num_views])


def _layout(layout: str, **options: str) -> dict[str, str]:
    """Core options that select a single screen layout."""
    return {
        "melonds_number_of_screen_layouts": "1",
        "melonds_screen_layout1": layout,
        **{f"melonds_{key}": value for key, value in options.items()},
    }


def _frame_size(emulator: ViewsSession) -> tuple[int, int]:
    """Return the size of the frame the core last sent, checked against its geometry."""
    # (as the core sent it, before the frontend rotates it)
    frame = emulator.video.screenshot(False)
    geometry = emulator.video.geometry
    assert frame is not None
    assert geometry is not None
    assert (frame.width, frame.height) == (geometry.base_width, geometry.base_height)
    return frame.width, frame.height


# --------------------------------------------------------------------------- #
# Whether the frame is packed for views, and how
# --------------------------------------------------------------------------- #


@pytest.mark.nds_rom
@pytest.mark.parametrize(
    ("status", "options", "views", "frame_size"),
    [
        # In the frontend's 2D mode, views only stand in for a layout they look the same as.
        pytest.param(
            FLAT,
            _layout("top-bottom"),
            (_top(0, 0, 0), _bottom(0, H, 1)),
            (W, H * 2),
            id="2d-top-bottom",
        ),
        pytest.param(
            FLAT,
            _layout("bottom-top"),
            (_bottom(0, 0, 0), _top(0, H, 1)),
            (W, H * 2),
            id="2d-bottom-top",
        ),
        pytest.param(FLAT, _layout("top"), (_top(0, 0, 0),), (W, H), id="2d-top-only"),
        pytest.param(FLAT, _layout("bottom"), (_bottom(0, 0, 0),), (W, H), id="2d-bottom-only"),
        pytest.param(FLAT, _layout("left-right"), (), (W * 2, H), id="2d-left-right"),
        pytest.param(FLAT, _layout("rotate-left"), (), (W, H * 2), id="2d-rotated"),
        pytest.param(
            FLAT, _layout("hybrid-top", hybrid_ratio="2"), (), (W * 3, H * 2), id="2d-hybrid"
        ),
        pytest.param(
            FLAT, _layout("top-bottom", screen_gap="64"), (), (W, H * 2 + 64), id="2d-screen-gap"
        ),
        pytest.param(
            FLAT,
            _layout("top-bottom", secondary_screen_scale="50"),
            (),
            (W, H + H // 2),
            id="2d-secondary-scale",
        ),
        # In its stereo modes the frontend arranges the screens whatever the layout is.
        pytest.param(
            STEREO,
            _layout("top-bottom", screen_gap="64", secondary_screen_scale="50"),
            (_top(0, 0, 0), _bottom(0, H, 1)),
            (W, H * 2),
            id="stereo-top-bottom",
        ),
        pytest.param(
            STEREO,
            _layout("left-right"),
            (_top(0, 0, 0), _bottom(W, 0, 1)),
            (W * 2, H),
            id="stereo-left-right",
        ),
        pytest.param(
            STEREO,
            _layout("right-left"),
            (_bottom(0, 0, 0), _top(W, 0, 1)),
            (W * 2, H),
            id="stereo-right-left",
        ),
        pytest.param(STEREO, _layout("top"), (_top(0, 0, 0),), (W, H), id="stereo-top-only"),
        pytest.param(
            STEREO, _layout("bottom"), (_bottom(0, 0, 0),), (W, H), id="stereo-bottom-only"
        ),
        # A layout that enlarges a screen is packed as a vertical one,
        # with the screen it focuses on first.
        pytest.param(
            STEREO,
            _layout("hybrid-top", hybrid_ratio="3"),
            (_top(0, 0, 0), _bottom(0, H, 1)),
            (W, H * 2),
            id="stereo-hybrid-top",
        ),
        pytest.param(
            STEREO,
            _layout("flipped-hybrid-bottom"),
            (_bottom(0, 0, 0), _top(0, H, 1)),
            (W, H * 2),
            id="stereo-flipped-hybrid-bottom",
        ),
        pytest.param(
            STEREO,
            _layout("largescreen-top"),
            (_top(0, 0, 0), _bottom(0, H, 1)),
            (W, H * 2),
            id="stereo-largescreen-top",
        ),
        pytest.param(
            STEREO,
            _layout("flipped-largescreen-bottom"),
            (_bottom(0, 0, 0), _top(0, H, 1)),
            (W, H * 2),
            id="stereo-flipped-largescreen-bottom",
        ),
        pytest.param(
            STEREO,
            _layout("rotate-left", screen_gap="64"),
            (_top(0, 0, 0), _bottom(0, H, 1)),
            (W, H * 2),
            id="stereo-rotated",
        ),
        pytest.param(
            HEADSET,
            _layout("left-right"),
            (_top(0, 0, 0), _bottom(W, 0, 1)),
            (W * 2, H),
            id="headset",
        ),
        # Nothing is packed for a frontend that wouldn't use it.
        pytest.param(NOT_PRESENTING, _layout("top-bottom"), (), (W, H * 2), id="not-presenting"),
        pytest.param(
            VideoViewsStatus.STEREO,
            _layout("left-right"),
            (),
            (W * 2, H),
            id="stereo-without-presents",
        ),
        pytest.param(None, _layout("top-bottom"), (), (W, H * 2), id="unknown-to-frontend"),
        pytest.param(
            STEREO,
            _layout("left-right", frontend_layout="disabled"),
            (),
            (W * 2, H),
            id="option-off",
        ),
    ],
)
def test_view_map(
    views_session: ViewsSessionFactory,
    nds_rom: Path,
    status: VideoViewsStatus | None,
    options: dict[str, str],
    views: tuple[retro_video_view, ...],
    frame_size: tuple[int, int],
) -> None:
    """The core sends the frontend a view map that matches the frame it draws."""
    with views_session(nds_rom, view_status=status, options=options) as emulator:
        for _ in range(5):
            emulator.run()

        assert isinstance(emulator.video, VideoViewsDriver)
        actual = _views_of(emulator.video.views)
        assert actual == views
        if not views:
            assert emulator.video.views is None

        assert emulator.rejected_maps == 0
        assert _frame_size(emulator) == frame_size

        # Every view lies inside the frame it describes
        for view in actual:
            assert view.x + view.width <= frame_size[0]
            assert view.y + view.height <= frame_size[1]


@pytest.mark.opengl
@pytest.mark.nds_rom
def test_view_map_follows_internal_resolution(
    views_session: ViewsSessionFactory, nds_rom: Path
) -> None:
    """The views are measured in the pixels of the frame, which the OpenGL renderer scales up."""
    options = {
        **_layout("left-right"),
        "melonds_render_mode": "opengl",
        "melonds_opengl_resolution": "2",
    }
    video = TrackingVideoDriver()

    with views_session(nds_rom, view_status=STEREO, video=video, options=options) as emulator:
        for _ in range(5):
            emulator.run()

        assert video.last_frame == "hardware"
        assert video.last_frame_size == (W * 4, H * 2)
        assert _views_of(video.views) == (_top(0, 0, 0, scale=2), _bottom(W, 0, 1, scale=2))
        assert emulator.rejected_maps == 0


@pytest.mark.nds_rom
def test_view_map_is_sent_with_every_frame(
    views_session: ViewsSessionFactory, nds_rom: Path
) -> None:
    """The map goes out again with each frame, which covers a frontend that dropped it."""
    expected = (_top(0, 0, 0), _bottom(0, H, 1))
    with views_session(nds_rom, view_status=FLAT, options=_layout("top-bottom")) as emulator:
        emulator.run()
        sent = len(emulator.accepted_maps)
        assert sent >= 1

        for _ in range(10):
            emulator.run()

        assert len(emulator.accepted_maps) == sent + 10
        assert all(sent_map == expected for sent_map in emulator.accepted_maps)
        assert emulator.rejected_maps == 0


@pytest.mark.nds_rom
def test_frontend_without_views_is_asked_once(
    views_session: ViewsSessionFactory, nds_rom: Path
) -> None:
    """A frontend that doesn't know the status call isn't asked again with every frame."""
    with views_session(nds_rom, view_status=None) as emulator:
        for _ in range(5):
            emulator.run()

        queries = emulator.status_queries
        assert queries >= 1

        for _ in range(20):
            emulator.run()

        assert isinstance(emulator.video, VideoViewsDriver)
        assert emulator.status_queries == queries
        assert emulator.accepted_maps == []
        assert emulator.rejected_maps == 0
        assert emulator.video.views is None


# --------------------------------------------------------------------------- #
# Changes while the game runs
# --------------------------------------------------------------------------- #


@pytest.mark.nds_rom
def test_view_map_follows_views_status(views_session: ViewsSessionFactory, nds_rom: Path) -> None:
    """
    The core takes its map back when the frontend stops presenting views,
    and sends it again after.
    """
    options = _layout("hybrid-top", hybrid_ratio="2")
    video = TrackingVideoDriver()

    with views_session(nds_rom, view_status=STEREO, video=video, options=options) as emulator:
        for _ in range(5):
            emulator.run()

        packed = (_top(0, 0, 0), _bottom(0, H, 1))
        assert _views_of(video.views) == packed
        assert video.last_frame_size == (W, H * 2)

        geometry = video.geometry
        assert geometry is not None
        max_size = (geometry.max_width, geometry.max_height)
        rebuilds = video.rebuilds

        # The player goes back to the frontend's 2D mode, where the hybrid layout is the core's own
        video.view_status = FLAT
        emulator.run()

        assert video.views is not None
        assert video.views.num_views == 0
        assert _views_of(video.views) == ()
        assert emulator.accepted_maps[-1] == ()
        assert video.last_frame_size == (W * 3, H * 2)

        # The empty map is sent once, not with every frame
        maps = len(emulator.accepted_maps)
        for _ in range(5):
            emulator.run()

        assert len(emulator.accepted_maps) == maps

        video.view_status = HEADSET
        emulator.run()

        assert _views_of(video.views) == packed
        assert video.last_frame_size == (W, H * 2)

        geometry = video.geometry
        assert geometry is not None
        assert (geometry.base_width, geometry.base_height) == (W, H * 2)

        # None of that is a reason for the frontend to start its video output over
        assert (geometry.max_width, geometry.max_height) == max_size
        assert video.rebuilds == rebuilds
        assert emulator.rejected_maps == 0


@pytest.mark.nds_rom
def test_view_map_follows_layout_hotkey(views_session: ViewsSessionFactory, nds_rom: Path) -> None:
    """Cycling the screen layout repacks the frame and updates the map."""

    def generate_input():
        yield from itertools.repeat(None, 10)
        yield JoypadState(r3=True)
        yield from itertools.repeat(None, 9)
        yield JoypadState(r3=True)
        yield from itertools.repeat(None)

    options = {
        "melonds_number_of_screen_layouts": "3",
        "melonds_screen_layout1": "top-bottom",
        "melonds_screen_layout2": "largescreen-bottom",
        "melonds_screen_layout3": "bottom",
    }

    with views_session(
        nds_rom, view_status=FLAT, input=generate_input, options=options
    ) as emulator:
        assert isinstance(emulator.video, VideoViewsDriver)

        for _ in range(10):
            emulator.run()

        assert _views_of(emulator.video.views) == (_top(0, 0, 0), _bottom(0, H, 1))
        assert _frame_size(emulator) == (W, H * 2)

        for _ in range(10):
            emulator.run()

        # A 2D frontend would stack the screens, which isn't what this layout looks like
        assert emulator.video.views is not None
        assert emulator.video.views.num_views == 0
        assert _frame_size(emulator) == (W * 3, H * 2)

        for _ in range(10):
            emulator.run()

        assert _views_of(emulator.video.views) == (_bottom(0, 0, 0),)
        assert _frame_size(emulator) == (W, H)
        assert emulator.rejected_maps == 0


@pytest.mark.nds_rom
def test_view_map_follows_options(views_session: ViewsSessionFactory, nds_rom: Path) -> None:
    """Turning the option off hands the layout back to the core."""
    with views_session(nds_rom, view_status=STEREO, options=_layout("left-right")) as emulator:
        assert isinstance(emulator.video, VideoViewsDriver)

        for _ in range(5):
            emulator.run()

        assert _views_of(emulator.video.views) == (_top(0, 0, 0), _bottom(W, 0, 1))

        emulator.options.variables["melonds_frontend_layout"] = "disabled"
        emulator.run()

        assert emulator.video.views is not None
        assert emulator.video.views.num_views == 0
        assert _frame_size(emulator) == (W * 2, H)

        emulator.options.variables["melonds_frontend_layout"] = "auto"
        emulator.run()

        assert _views_of(emulator.video.views) == (_top(0, 0, 0), _bottom(W, 0, 1))
        assert emulator.rejected_maps == 0


@pytest.mark.nds_rom
def test_2d_views_follow_gap_and_secondary_scale_options(
    views_session: ViewsSessionFactory, nds_rom: Path
) -> None:
    """In 2D mode, changing screen gap or secondary scale hands the layout back and forth."""
    packed = (_top(0, 0, 0), _bottom(0, H, 1))

    with views_session(nds_rom, view_status=FLAT, options=_layout("top-bottom")) as emulator:
        assert isinstance(emulator.video, VideoViewsDriver)

        for _ in range(5):
            emulator.run()

        assert _views_of(emulator.video.views) == packed
        assert _frame_size(emulator) == (W, H * 2)

        emulator.options.variables["melonds_screen_gap"] = "16"
        emulator.run()

        assert emulator.video.views is not None
        assert emulator.video.views.num_views == 0
        assert _frame_size(emulator) == (W, H * 2 + 16)

        emulator.options.variables["melonds_screen_gap"] = "0"
        emulator.run()

        assert _views_of(emulator.video.views) == packed
        assert _frame_size(emulator) == (W, H * 2)

        emulator.options.variables["melonds_secondary_screen_scale"] = "50"
        emulator.run()

        assert emulator.video.views is not None
        assert emulator.video.views.num_views == 0
        assert _frame_size(emulator) == (W, H + H // 2)

        emulator.options.variables["melonds_secondary_screen_scale"] = "100"
        emulator.run()

        assert _views_of(emulator.video.views) == packed
        assert _frame_size(emulator) == (W, H * 2)
        assert emulator.rejected_maps == 0


@pytest.mark.no_skip_error_screen
def test_error_screen_sends_video_views(views_session: ViewsSessionFactory) -> None:
    """The in-core error screen packs views and follows status changes like gameplay."""
    packed = (_top(0, 0, 0), _bottom(0, H, 1))

    with views_session(view_status=FLAT, options=_layout("top-bottom")) as emulator:
        assert isinstance(emulator.video, VideoViewsDriver)
        console_exists = emulator.get_proc_address(
            b"melondsds_console_exists", TypedFunctionPointer[c_bool, []]
        )
        assert console_exists is not None
        assert not console_exists()

        for _ in range(5):
            emulator.run()

        assert _views_of(emulator.video.views) == packed
        assert _frame_size(emulator) == (W, H * 2)

        emulator.video.view_status = NOT_PRESENTING
        emulator.run()

        assert emulator.video.views is not None
        assert emulator.video.views.num_views == 0
        assert _frame_size(emulator) == (W, H * 2)

        emulator.video.view_status = STEREO
        emulator.run()

        assert _views_of(emulator.video.views) == packed
        assert _frame_size(emulator) == (W, H * 2)
        assert emulator.rejected_maps == 0


# --------------------------------------------------------------------------- #
# Rotation and the touch screen
# --------------------------------------------------------------------------- #


def _touch(x: float, y: float, frame_size: tuple[int, int]):
    """
    Idle for a few frames, then hold the pointer at a point in the frame.

    A frontend reports a touch on any screen it shows as a point in the packed frame,
    inside that screen's view.
    """
    pointer = Pointer(
        round((x / frame_size[0] * 2 - 1) * 0x7FFF),
        round((y / frame_size[1] * 2 - 1) * 0x7FFF),
        True,
    )

    def generate_input():
        yield from itertools.repeat(None, 5)
        yield from itertools.repeat(pointer)

    return generate_input


def _touch_position(emulator: ViewsSession) -> tuple[int, int]:
    """Where the emulated touch screen is being touched, in its own pixels."""
    touch_x = emulator.get_proc_address(b"melondsds_touch_x", TypedFunctionPointer[c_int, []])
    touch_y = emulator.get_proc_address(b"melondsds_touch_y", TypedFunctionPointer[c_int, []])
    assert touch_x is not None
    assert touch_y is not None
    return touch_x(), touch_y()


@pytest.mark.nds_rom
@pytest.mark.parametrize(
    ("layout", "bottom_screen", "frame_size"),
    [
        pytest.param("top-bottom", (0, H), (W, H * 2), id="top-bottom"),
        pytest.param("left-right", (W, 0), (W * 2, H), id="left-right"),
        pytest.param("hybrid-bottom", (0, 0), (W, H * 2), id="hybrid-bottom"),
        pytest.param("bottom", (0, 0), (W, H), id="bottom-only"),
    ],
)
def test_touch_lands_in_the_touch_screens_view(
    views_session: ViewsSessionFactory,
    nds_rom: Path,
    layout: str,
    bottom_screen: tuple[int, int],
    frame_size: tuple[int, int],
) -> None:
    """A touch inside the bottom screen's view touches the same spot on the emulated screen."""
    # The middle of the pixel a quarter of the way across and down the screen
    point = (bottom_screen[0] + 64.5, bottom_screen[1] + 48.5)

    with views_session(
        nds_rom, view_status=STEREO, input=_touch(*point, frame_size), options=_layout(layout)
    ) as emulator:
        for _ in range(10):
            emulator.run()

        assert _frame_size(emulator) == frame_size
        assert _touch_position(emulator) == (64, 48)


@pytest.mark.opengl
@pytest.mark.nds_rom
def test_touch_lands_in_scaled_view(views_session: ViewsSessionFactory, nds_rom: Path) -> None:
    """A touch inside a 2x OpenGL view maps back to native touch screen pixels."""
    frame_size = (W * 4, H * 2)
    point = (W * 2 + 64.5 * 2, 48.5 * 2)
    options = {
        **_layout("left-right"),
        "melonds_render_mode": "opengl",
        "melonds_opengl_resolution": "2",
    }
    video = TrackingVideoDriver()

    with views_session(
        nds_rom,
        view_status=STEREO,
        video=video,
        input=_touch(*point, frame_size),
        options=options,
    ) as emulator:
        for _ in range(10):
            emulator.run()

        assert video.last_frame == "hardware"
        assert video.last_frame_size == frame_size
        assert _touch_position(emulator) == (64, 48)


@pytest.mark.nds_rom
@pytest.mark.parametrize(
    ("layout", "rotation", "touch"),
    [
        # Each expected spot is where the pixel a quarter of the way across and down
        # the screen *as displayed* ends up once the screen is turned back upright.
        pytest.param("rotate-left", Rotation.NINETY, (191, 48), id="left"),
        pytest.param("rotate-180", Rotation.ONE_EIGHTY, (191, 143), id="upside-down"),
        pytest.param("rotate-right", Rotation.TWO_SEVENTY, (64, 143), id="right"),
    ],
)
def test_rotated_views_turn_the_touch_within_the_screen(
    views_session: ViewsSessionFactory,
    nds_rom: Path,
    layout: str,
    rotation: Rotation,
    touch: tuple[int, int],
) -> None:
    """
    A frontend turns each view on its own for a rotated layout,
    so a touch turns about the middle of the touch screen rather than the middle of the frame.
    """
    frame_size = (W, H * 2)

    # The frontend reports a touch as far across the view's rectangle
    # as it is across the turned screen that the player sees.
    point = (64.5, H + 48.5)

    with views_session(
        nds_rom, view_status=STEREO, input=_touch(*point, frame_size), options=_layout(layout)
    ) as emulator:
        assert isinstance(emulator.video, VideoViewsDriver)

        for _ in range(10):
            emulator.run()

        assert emulator.video.rotation == rotation
        assert _views_of(emulator.video.views) == (_top(0, 0, 0), _bottom(0, H, 1))
        assert _frame_size(emulator) == frame_size
        assert _touch_position(emulator) == touch


@pytest.mark.nds_rom
def test_touch_updates_on_views_status_transition(
    views_session: ViewsSessionFactory, nds_rom: Path
) -> None:
    """Touch coordinates match the new view layout on the same frame the view status changes."""
    frame_size = (W, H * 2)
    point = (64.5, H + 48.5)
    pointer = Pointer(
        round((point[0] / frame_size[0] * 2 - 1) * 0x7FFF),
        round((point[1] / frame_size[1] * 2 - 1) * 0x7FFF),
        True,
    )

    # Frame 0: starting directly in STEREO with a rotated layout must already use view touch math.
    with views_session(
        nds_rom,
        view_status=STEREO,
        input=lambda: itertools.repeat(pointer),
        options=_layout("rotate-left"),
    ) as emulator:
        emulator.run()
        assert _touch_position(emulator) == (191, 48)

    # Mid-session: switching FLAT -> STEREO must update touch math before that frame reads input.
    with views_session(
        nds_rom,
        view_status=FLAT,
        input=_touch(*point, frame_size),
        options=_layout("rotate-left"),
    ) as emulator:
        assert isinstance(emulator.video, VideoViewsDriver)

        for _ in range(5):
            emulator.run()

        emulator.video.view_status = STEREO
        emulator.run()
        assert _touch_position(emulator) == (191, 48)


@pytest.mark.nds_rom
def test_rotated_touch_without_views_turns_around_frame(
    views_session: ViewsSessionFactory, nds_rom: Path
) -> None:
    """
    Without active views,
    a rotated layout keeps turning pointer input around the whole frame.
    """
    # In rotate-left without views, the bottom screen is the right half of the rotated frame.
    # Normalized pointer (u, v) turns +90 deg CCW to (-v, u) before mapping into (W, H * 2).
    pointer = Pointer(
        round((48.5 / H) * 0x7FFF),
        round((-(191.5 - W / 2) / (W / 2)) * 0x7FFF),
        True,
    )

    def generate_input():
        yield from itertools.repeat(None, 5)
        yield from itertools.repeat(pointer)

    with views_session(
        nds_rom, view_status=NOT_PRESENTING, input=generate_input, options=_layout("rotate-left")
    ) as emulator:
        assert isinstance(emulator.video, VideoViewsDriver)

        for _ in range(10):
            emulator.run()

        assert emulator.video.views is None
        assert emulator.video.rotation == Rotation.NINETY
        assert _touch_position(emulator) == (191, 48)


# --------------------------------------------------------------------------- #
# Core options
# --------------------------------------------------------------------------- #


@pytest.mark.nds_rom
def test_stereo_views_hide_the_options_they_override(
    views_session: ViewsSessionFactory, nds_rom: Path
) -> None:
    """The options that only shape the core's own layouts are hidden while they do nothing."""
    options = {
        "melonds_number_of_screen_layouts": "2",
        "melonds_screen_layout1": "top-bottom",
        "melonds_screen_layout2": "hybrid-top",
    }

    with views_session(nds_rom, view_status=FLAT, options=options) as emulator:
        assert isinstance(emulator.video, VideoViewsDriver)
        visibility = emulator.options.visibility

        # In the frontend's 2D mode these decide whether the frontend arranges the screens at all
        for _ in range(5):
            emulator.run()

        for key in OWN_LAYOUT_OPTIONS:
            assert visibility[key], key

        emulator.video.view_status = STEREO
        emulator.run()

        for key in OWN_LAYOUT_OPTIONS:
            assert not visibility[key], key

        # The layouts themselves still choose which screens are shown and in what order
        assert visibility["melonds_number_of_screen_layouts"]
        assert visibility["melonds_screen_layout1"]
        assert visibility["melonds_frontend_layout"]

        # Returning to 2D makes the options visible again, and a headset hides them again
        emulator.video.view_status = FLAT
        emulator.run()

        for key in OWN_LAYOUT_OPTIONS:
            assert visibility[key], key

        emulator.video.view_status = HEADSET
        emulator.run()

        for key in OWN_LAYOUT_OPTIONS:
            assert not visibility[key], key

        # The frontend asks again after an option changes, before the core reads it
        emulator.options.variables["melonds_frontend_layout"] = "disabled"

        for key in OWN_LAYOUT_OPTIONS:
            assert visibility[key], key

        emulator.options.variables["melonds_frontend_layout"] = "auto"

        for key in OWN_LAYOUT_OPTIONS:
            assert not visibility[key], key

    # Starting directly in STEREO hides the overridden options on load, before the first frame
    with views_session(nds_rom, view_status=STEREO, options=options) as emulator:
        visibility = emulator.options.visibility

        for key in OWN_LAYOUT_OPTIONS:
            assert not visibility[key], key
