// ImageWalker by Zac Walker
// The symbols ImageWalker 3.0 draws: code points of the Fluent UI System Icons font it embeds
// (Res/FluentSystemIcons-Resizable.ttf), so they are the same on every system. Each is the 20-pixel
// outline icon its comment names; take new ones from the same font, as Diffractor's tools/fluent_icons.py
// reads them.

#pragma once

#include <libdesktop/ui.h>

enum class icon_index
{
	none = 0,
	menu = 0xEB58,                 // line_horizontal_3
	back = 0xE115,                 // arrow_left
	forward = 0xE141,              // arrow_right
	parent = 0xE1A7,               // arrow_up
	refresh = 0xE0BF,              // arrow_clockwise
	folder = 0xE8EB,               // folder
	folder_open = 0xE90B,          // folder_open
	open_folder = 0xECF6,          // open_folder
	folder_tree = 0xED28,          // panel_left
	details = 0xE07F,              // apps_list_detail
	thumbnails = 0xE9C1,           // grid
	matrix = 0xE9C3,               // grid_dots
	fullscreen = 0xE951,           // full_screen_maximize
	fullscreen_exit = 0xE953,      // full_screen_minimize
	fit = 0xE0F7,                  // arrow_fit
	actual_size = 0xEF19,          // ratio_one_to_one
	zoom_in = 0xF60F,              // zoom_in
	zoom_out = 0xF611,             // zoom_out
	sort = 0xE14F,                 // arrow_sort
	filter = 0xE8A7,               // filter
	photo = 0xEA52,                // image
	photos = 0xEA6A,               // image_multiple
	video = 0xF4FB,                // video
	audio = 0xF0E9,                // sound_wave_circle
	document = 0xE6E9,             // document
	settings = 0xF00F,             // settings
	tools = 0xF5FF,                // wrench_screwdriver
	help = 0xEF07,                 // question_circle
	info = 0xEA88,                 // info
	theme = 0xE619,                // dark_theme
	convert = 0xE16F,              // arrow_swap
	rename = 0xEF5D,               // rename
	edit = 0xEA66,                 // image_edit
	copy = 0xE5D7,                 // copy
	cut = 0xE617,                  // cut
	paste = 0xE4F2,                // clipboard_paste
	del = 0xE66D,                  // delete
	undo = 0xE1A5,                 // arrow_undo
	redo = 0xE131,                 // arrow_redo
	save = 0xEF99,                 // save
	save_copy = 0xEF9D,            // save_copy
	rotate_clockwise = 0xE143,     // arrow_rotate_clockwise
	rotate_anticlockwise = 0xE145, // arrow_rotate_counterclockwise
	crop = 0xE5E9,                 // crop
	color = 0xE566,                // color
	compare = 0xEAA1,              // item_compare
	preview = 0xE883,              // eye
	straighten = 0xF55F,           // wand
	reset = 0xE13F,                // arrow_reset
	detect = 0xEFB7,               // scan_object
	corners = 0xF0C5,              // slide_size
	play = 0xEE8D,                 // play
	pause = 0xED5B,                // pause
	stop = 0xF189,                 // stop
	mute = 0xF113,                 // speaker_mute
	volume = 0xF109,               // speaker_2
	volume_low = 0xF107,           // speaker_1
	volume_lowest = 0xF105,        // speaker_0
	repeat_all = 0xE135,           // arrow_repeat_all
	repeat_one = 0xE133,           // arrow_repeat_1
	repeat_none = 0xE137,          // arrow_repeat_all_off
	next_item = 0xEA5C,            // image_arrow_forward
	media_options = 0xECFA,        // options
	trim = 0xF121,                 // split_vertical
	analyze = 0xEFD7,              // search
	run = 0xE460,                  // checkmark
	cancel = 0xE6D3,               // dismiss
	close = 0xE6D3,                // dismiss
	check = 0xE460,                // checkmark
	minimize = 0xEB4E,             // line_horizontal_1
	maximize = 0xEC2A,             // maximize
	restore = 0xF149,              // square_multiple
	expand = 0xE117,               // arrow_maximize
	checkbox_off = 0xE45C,         // checkbox_unchecked
	checkbox_on = 0xE453,          // checkbox_checked (filled)
	radio_off = 0xE494,            // circle
	radio_on = 0xEF12,             // radio_button (filled)
	chevron_right = 0xE48E,        // chevron_right
	chevron_down = 0xE488,         // chevron_down
	more = 0xEC72,                 // more_horizontal
	copy_to_folder = 0xE5DB,       // copy_arrow_right
	move_to_folder = 0xE919,       // folder_swap
	open_with = 0xECF4,            // open
	app = 0xE06D,                  // app_generic
	pin = 0xEE75,                  // pin
	hard_drive = 0xE9EF,           // hard_drive
	error = 0xE877,                // error_circle
	toolbox = 0xF48D,              // toolbox
	exit = 0xF08D,                 // sign_out
	guide = 0xE25A,                // book_open
	theme_system = 0xE685,         // desktop
	theme_light = 0xF597,          // weather_sunny
	theme_dark = 0xF57D,           // weather_moon
	mode_bar = 0xED39,             // panel_left_text
	filmstrip = 0xE89D,            // filmstrip
	select_all = 0xEFED,           // select_all_on
	slideshow = 0xF0BD,            // slide_play
	options = 0xF5F1,              // window_settings
	other_screen = 0xE68B,         // desktop_arrow_right
	music = 0xEC90,                // music_note_2
	download = 0xE0DD,             // arrow_download
	desktop = 0xE685,              // desktop
	camera = 0xE3C2,               // camera
	location = 0xEB8C,             // location
	time = 0xE508,                 // clock
	calendar = 0xE32E,             // calendar_ltr
	star = 0xF15D,                 // star
	star_filled = 0xF15C,          // star (filled)
	tag = 0xF283,                  // tag
	people = 0xED75,               // people
	dimensions = 0xEF93,           // ruler
	streams = 0xECFA,              // options
	selection = 0xEADD,            // layer_diagonal
	add = 0xE00D,                  // add
	back_image = 0xEA58,           // image_arrow_back
	next_image = 0xEA5C,           // image_arrow_forward
	lightbulb = 0xEB3A,            // lightbulb
	scan_text = 0xEFBD,            // scan_text
	headphones = 0xE9FF,           // headphones
	small_left = 0xE3DB,           // caret_left
	small_right = 0xE3DD,          // caret_right
	orientation = 0xED02,          // orientation
	retro = 0xE967,                // games
	disk = 0xF18B,                 // storage
	person = 0xEDB3,               // person
	link = 0xEB68,                 // link
	repair = 0xF5FD,               // wrench
	copyright = 0xA9,
};

namespace iw::icons
{
	// The icon font, embedded in the executable, and the glyphs libdesktop's own chrome draws from it: a menu's
	// check, check boxes, radio buttons and the window's caption buttons. Once, before anything draws.
	void install();
}
