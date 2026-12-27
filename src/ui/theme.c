#include "ui/theme.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static void fmt_hex(wui_tk_color c, char out[10])
{
    snprintf(out, 10, "#%02x%02x%02x%02x", c.r, c.g, c.b, c.a);
}

static const wsap_theme WSAP_THEMES[] = {
    {
        .name = "One Dark",
        .dark = true,
        .bg = { 0x28, 0x2c, 0x34, 0xff },
        .surface = { 0x21, 0x25, 0x2b, 0xff },
        .panel = { 0x1e, 0x22, 0x28, 0xff },
        .elevated = { 0x2c, 0x31, 0x3a, 0xff },
        .border = { 0x34, 0x3a, 0x46, 0xff },
        .fg = { 0xdc, 0xe0, 0xe5, 0xff },
        .fg_muted = { 0x7f, 0x87, 0x94, 0xff },
        .accent = { 0x61, 0xaf, 0xef, 0xff },
        .accent_hover = { 0x79, 0xbe, 0xf7, 0xff },
        .accent_fg = { 0x10, 0x14, 0x1b, 0xff },
        .hover = { 0x2e, 0x34, 0x40, 0xff },
        .active = { 0x36, 0x3e, 0x4c, 0xff },
        .selection = { 0x33, 0x4a, 0x6e, 0xaa },
        .find_match = { 0xe5, 0xc0, 0x7b, 0x44 },
        .find_active = { 0xe5, 0xc0, 0x7b, 0x88 },
        .line_active = { 0x2f, 0x34, 0x3e, 0xff },
        .gutter_fg = { 0x5c, 0x63, 0x70, 0xff },
        .gutter_active_fg = { 0xab, 0xb2, 0xbf, 0xff },
        .caret = { 0x61, 0xaf, 0xef, 0xff },
        .error = { 0xe0, 0x6c, 0x75, 0xff },
        .warning = { 0xe5, 0xc0, 0x7b, 0xff },
        .info = { 0x61, 0xaf, 0xef, 0xff },
        .hint = { 0x56, 0xb6, 0xc2, 0xff },
        .git_added = { 0x98, 0xc3, 0x79, 0xff },
        .git_modified = { 0xe5, 0xc0, 0x7b, 0xff },
        .git_deleted = { 0xe0, 0x6c, 0x75, 0xff },
        .whitespace = { 0x43, 0x4a, 0x56, 0xff },
        .tok = {
            { 0xdc, 0xe0, 0xe5, 0xff }, /* DEFAULT */
            { 0xc6, 0x78, 0xdd, 0xff }, /* KEYWORD */
            { 0xe5, 0xc0, 0x7b, 0xff }, /* TYPE */
            { 0x98, 0xc3, 0x79, 0xff }, /* STRING */
            { 0x67, 0x6f, 0x7d, 0xff }, /* COMMENT */
            { 0xd1, 0x9a, 0x66, 0xff }, /* NUMBER */
            { 0x61, 0xaf, 0xef, 0xff }, /* FUNCTION */
            { 0xd1, 0x9a, 0x66, 0xff }, /* CONSTANT */
            { 0x56, 0xb6, 0xc2, 0xff }, /* OPERATOR */
            { 0xab, 0xb2, 0xbf, 0xff }, /* PUNCTUATION */
            { 0xc6, 0x78, 0xdd, 0xff }, /* PREPROC */
            { 0xe5, 0xc0, 0x7b, 0xff }, /* ATTRIBUTE */
            { 0xe0, 0x6c, 0x75, 0xff }, /* HEADING */
            { 0xc6, 0x78, 0xdd, 0xff }, /* EMPHASIS */
            { 0x61, 0xaf, 0xef, 0xff }, /* LINK */
            { 0xe0, 0x6c, 0x75, 0xff }, /* VARIABLE */
            { 0xe0, 0x6c, 0x75, 0xff }, /* FIELD */
            { 0xd1, 0x9a, 0x66, 0xff }, /* PROPERTY */
            { 0xe0, 0x6c, 0x75, 0xff }, /* TAG */
            { 0xff, 0x55, 0x55, 0xff }, /* ERROR */
        },
        .ansi = {
            0xff282c34u, 0xffe06c75u, 0xff98c379u, 0xffe5c07bu,
            0xff61afefu, 0xffc678ddu, 0xff56b6c2u, 0xffabb2bfu,
            0xff5c6370u, 0xffe06c75u, 0xff98c379u, 0xffe5c07bu,
            0xff61afefu, 0xffc678ddu, 0xff56b6c2u, 0xffffffffu,
        },
    },
    {
        .name = "Zed Dark",
        .dark = true,
        .bg = { 0x1e, 0x22, 0x2a, 0xff },
        .surface = { 0x19, 0x1c, 0x22, 0xff },
        .panel = { 0x16, 0x19, 0x1f, 0xff },
        .elevated = { 0x25, 0x29, 0x32, 0xff },
        .border = { 0x2c, 0x31, 0x3c, 0xff },
        .fg = { 0xdc, 0xe0, 0xe5, 0xff },
        .fg_muted = { 0x78, 0x80, 0x8e, 0xff },
        .accent = { 0x74, 0xad, 0xe8, 0xff },
        .accent_hover = { 0x8c, 0xbe, 0xf2, 0xff },
        .accent_fg = { 0x0f, 0x12, 0x17, 0xff },
        .hover = { 0x26, 0x2b, 0x35, 0xff },
        .active = { 0x2f, 0x36, 0x43, 0xff },
        .selection = { 0x2e, 0x48, 0x68, 0xb0 },
        .find_match = { 0xdf, 0xc1, 0x84, 0x44 },
        .find_active = { 0xdf, 0xc1, 0x84, 0x88 },
        .line_active = { 0x24, 0x29, 0x33, 0xff },
        .gutter_fg = { 0x4d, 0x55, 0x63, 0xff },
        .gutter_active_fg = { 0xb5, 0xbc, 0xc8, 0xff },
        .caret = { 0x74, 0xad, 0xe8, 0xff },
        .error = { 0xd0, 0x72, 0x77, 0xff },
        .warning = { 0xde, 0xc1, 0x84, 0xff },
        .info = { 0x74, 0xad, 0xe8, 0xff },
        .hint = { 0x6e, 0xb4, 0xbf, 0xff },
        .git_added = { 0xa1, 0xc1, 0x81, 0xff },
        .git_modified = { 0xde, 0xc1, 0x84, 0xff },
        .git_deleted = { 0xd0, 0x72, 0x77, 0xff },
        .whitespace = { 0x36, 0x3d, 0x49, 0xff },
        .tok = {
            { 0xdc, 0xe0, 0xe5, 0xff }, { 0xb4, 0x77, 0xcf, 0xff },
            { 0x6e, 0xb4, 0xbf, 0xff }, { 0xa1, 0xc1, 0x81, 0xff },
            { 0x5d, 0x65, 0x73, 0xff }, { 0xd1, 0x9a, 0x72, 0xff },
            { 0x73, 0xad, 0xe9, 0xff }, { 0xdf, 0xc1, 0x84, 0xff },
            { 0x6e, 0xb4, 0xbf, 0xff }, { 0xa5, 0xad, 0xba, 0xff },
            { 0xb4, 0x77, 0xcf, 0xff }, { 0xde, 0xc1, 0x84, 0xff },
            { 0xd0, 0x72, 0x77, 0xff }, { 0xb4, 0x77, 0xcf, 0xff },
            { 0x74, 0xad, 0xe8, 0xff }, { 0xd0, 0x72, 0x77, 0xff },
            { 0xd0, 0x72, 0x77, 0xff }, { 0xd1, 0x9a, 0x72, 0xff },
            { 0x73, 0xad, 0xe9, 0xff }, { 0xff, 0x61, 0x61, 0xff },
        },
        .ansi = {
            0xff1e222au, 0xffd07277u, 0xffa1c181u, 0xffdec184u,
            0xff74ade8u, 0xffb477cfu, 0xff6eb4bfu, 0xffdce0e5u,
            0xff5d6573u, 0xffe07d82u, 0xffb2d192u, 0xffecd094u,
            0xff89bef5u, 0xffc88ce2u, 0xff84c8d3u, 0xffffffffu,
        },
    },
    {
        .name = "One Light",
        .dark = false,
        .bg = { 0xfa, 0xfa, 0xfa, 0xff },
        .surface = { 0xf0, 0xf0, 0xf2, 0xff },
        .panel = { 0xea, 0xeb, 0xee, 0xff },
        .elevated = { 0xff, 0xff, 0xff, 0xff },
        .border = { 0xd7, 0xda, 0xe0, 0xff },
        .fg = { 0x24, 0x29, 0x33, 0xff },
        .fg_muted = { 0x68, 0x6f, 0x7c, 0xff },
        .accent = { 0x40, 0x78, 0xf2, 0xff },
        .accent_hover = { 0x2b, 0x63, 0xe0, 0xff },
        .accent_fg = { 0xff, 0xff, 0xff, 0xff },
        .hover = { 0xe4, 0xe6, 0xeb, 0xff },
        .active = { 0xd9, 0xdf, 0xe9, 0xff },
        .selection = { 0xbf, 0xd4, 0xf8, 0xb0 },
        .find_match = { 0xf0, 0xc6, 0x56, 0x55 },
        .find_active = { 0xf0, 0xc6, 0x56, 0xaa },
        .line_active = { 0xf2, 0xf4, 0xf8, 0xff },
        .gutter_fg = { 0x9d, 0xa5, 0xb4, 0xff },
        .gutter_active_fg = { 0x38, 0x3a, 0x42, 0xff },
        .caret = { 0x40, 0x78, 0xf2, 0xff },
        .error = { 0xe4, 0x56, 0x49, 0xff },
        .warning = { 0xc1, 0x84, 0x01, 0xff },
        .info = { 0x40, 0x78, 0xf2, 0xff },
        .hint = { 0x01, 0x84, 0xbc, 0xff },
        .git_added = { 0x50, 0xa1, 0x4f, 0xff },
        .git_modified = { 0xc1, 0x84, 0x01, 0xff },
        .git_deleted = { 0xe4, 0x56, 0x49, 0xff },
        .whitespace = { 0xc9, 0xcc, 0xd4, 0xff },
        .tok = {
            { 0x24, 0x29, 0x33, 0xff }, { 0xa6, 0x26, 0xa4, 0xff },
            { 0xc1, 0x84, 0x01, 0xff }, { 0x50, 0xa1, 0x4f, 0xff },
            { 0x8b, 0x90, 0x9b, 0xff }, { 0x98, 0x68, 0x01, 0xff },
            { 0x40, 0x78, 0xf2, 0xff }, { 0x98, 0x68, 0x01, 0xff },
            { 0x01, 0x84, 0xbc, 0xff }, { 0x38, 0x3a, 0x42, 0xff },
            { 0xa6, 0x26, 0xa4, 0xff }, { 0xc1, 0x84, 0x01, 0xff },
            { 0xe4, 0x56, 0x49, 0xff }, { 0xa6, 0x26, 0xa4, 0xff },
            { 0x40, 0x78, 0xf2, 0xff }, { 0xe4, 0x56, 0x49, 0xff },
            { 0xe4, 0x56, 0x49, 0xff }, { 0x98, 0x68, 0x01, 0xff },
            { 0xe4, 0x56, 0x49, 0xff }, { 0xd0, 0x20, 0x20, 0xff },
        },
        .ansi = {
            0xff383a42u, 0xffe45649u, 0xff50a14fu, 0xffc18401u,
            0xff4078f2u, 0xffa626a4u, 0xff0184bcu, 0xfffafafau,
            0xff696c77u, 0xffe45649u, 0xff50a14fu, 0xffc18401u,
            0xff4078f2u, 0xffa626a4u, 0xff0184bcu, 0xffffffffu,
        },
    },
    {
        .name = "Tokyo Night",
        .dark = true,
        .bg = { 0x1a, 0x1b, 0x26, 0xff },
        .surface = { 0x16, 0x16, 0x1e, 0xff },
        .panel = { 0x13, 0x14, 0x1b, 0xff },
        .elevated = { 0x24, 0x28, 0x3b, 0xff },
        .border = { 0x29, 0x2e, 0x42, 0xff },
        .fg = { 0xc0, 0xca, 0xf5, 0xff },
        .fg_muted = { 0x69, 0x71, 0x92, 0xff },
        .accent = { 0x7a, 0xa2, 0xf7, 0xff },
        .accent_hover = { 0x94, 0xb6, 0xff, 0xff },
        .accent_fg = { 0x11, 0x12, 0x1a, 0xff },
        .hover = { 0x23, 0x27, 0x3a, 0xff },
        .active = { 0x2b, 0x31, 0x48, 0xff },
        .selection = { 0x33, 0x46, 0x7c, 0xaa },
        .find_match = { 0xe0, 0xaf, 0x68, 0x44 },
        .find_active = { 0xe0, 0xaf, 0x68, 0x88 },
        .line_active = { 0x20, 0x23, 0x33, 0xff },
        .gutter_fg = { 0x4a, 0x51, 0x6d, 0xff },
        .gutter_active_fg = { 0xa9, 0xb1, 0xd6, 0xff },
        .caret = { 0xc0, 0xca, 0xf5, 0xff },
        .error = { 0xf7, 0x76, 0x8e, 0xff },
        .warning = { 0xe0, 0xaf, 0x68, 0xff },
        .info = { 0x7a, 0xa2, 0xf7, 0xff },
        .hint = { 0x7d, 0xcf, 0xff, 0xff },
        .git_added = { 0x9e, 0xce, 0x6a, 0xff },
        .git_modified = { 0xe0, 0xaf, 0x68, 0xff },
        .git_deleted = { 0xf7, 0x76, 0x8e, 0xff },
        .whitespace = { 0x34, 0x3a, 0x52, 0xff },
        .tok = {
            { 0xc0, 0xca, 0xf5, 0xff }, { 0xbb, 0x9a, 0xf7, 0xff },
            { 0x2a, 0xc3, 0xde, 0xff }, { 0x9e, 0xce, 0x6a, 0xff },
            { 0x56, 0x5f, 0x89, 0xff }, { 0xff, 0x9e, 0x64, 0xff },
            { 0x7a, 0xa2, 0xf7, 0xff }, { 0xff, 0x9e, 0x64, 0xff },
            { 0x89, 0xdd, 0xff, 0xff }, { 0x89, 0xdd, 0xff, 0xff },
            { 0x7d, 0xcf, 0xff, 0xff }, { 0xe0, 0xaf, 0x68, 0xff },
            { 0x7a, 0xa2, 0xf7, 0xff }, { 0xbb, 0x9a, 0xf7, 0xff },
            { 0x73, 0xda, 0xca, 0xff }, { 0xc0, 0xca, 0xf5, 0xff },
            { 0x73, 0xda, 0xca, 0xff }, { 0x73, 0xda, 0xca, 0xff },
            { 0xf7, 0x76, 0x8e, 0xff }, { 0xdb, 0x4b, 0x4b, 0xff },
        },
        .ansi = {
            0xff15161eu, 0xfff7768eu, 0xff9ece6au, 0xffe0af68u,
            0xff7aa2f7u, 0xffbb9af7u, 0xff7dcfffu, 0xffa9b1d6u,
            0xff414868u, 0xfff7768eu, 0xff9ece6au, 0xffe0af68u,
            0xff7aa2f7u, 0xffbb9af7u, 0xff7dcfffu, 0xffc0caf5u,
        },
    },
    {
        .name = "Gruvbox Dark",
        .dark = true,
        .bg = { 0x28, 0x28, 0x28, 0xff },
        .surface = { 0x1d, 0x20, 0x21, 0xff },
        .panel = { 0x19, 0x1b, 0x1c, 0xff },
        .elevated = { 0x32, 0x30, 0x2f, 0xff },
        .border = { 0x3c, 0x38, 0x36, 0xff },
        .fg = { 0xeb, 0xdb, 0xb2, 0xff },
        .fg_muted = { 0x92, 0x83, 0x74, 0xff },
        .accent = { 0x83, 0xa5, 0x98, 0xff },
        .accent_hover = { 0x9d, 0xbe, 0xb2, 0xff },
        .accent_fg = { 0x1d, 0x20, 0x21, 0xff },
        .hover = { 0x32, 0x30, 0x2f, 0xff },
        .active = { 0x3c, 0x38, 0x36, 0xff },
        .selection = { 0x50, 0x49, 0x45, 0xcc },
        .find_match = { 0xfa, 0xbd, 0x2f, 0x44 },
        .find_active = { 0xfa, 0xbd, 0x2f, 0x88 },
        .line_active = { 0x32, 0x30, 0x2f, 0xff },
        .gutter_fg = { 0x66, 0x5c, 0x54, 0xff },
        .gutter_active_fg = { 0xfa, 0xbd, 0x2f, 0xff },
        .caret = { 0xeb, 0xdb, 0xb2, 0xff },
        .error = { 0xfb, 0x49, 0x34, 0xff },
        .warning = { 0xfa, 0xbd, 0x2f, 0xff },
        .info = { 0x83, 0xa5, 0x98, 0xff },
        .hint = { 0x8e, 0xc0, 0x7c, 0xff },
        .git_added = { 0xb8, 0xbb, 0x26, 0xff },
        .git_modified = { 0xfa, 0xbd, 0x2f, 0xff },
        .git_deleted = { 0xfb, 0x49, 0x34, 0xff },
        .whitespace = { 0x46, 0x40, 0x3c, 0xff },
        .tok = {
            { 0xeb, 0xdb, 0xb2, 0xff }, { 0xfb, 0x49, 0x34, 0xff },
            { 0xfa, 0xbd, 0x2f, 0xff }, { 0xb8, 0xbb, 0x26, 0xff },
            { 0x92, 0x83, 0x74, 0xff }, { 0xd3, 0x86, 0x9b, 0xff },
            { 0x8e, 0xc0, 0x7c, 0xff }, { 0xd3, 0x86, 0x9b, 0xff },
            { 0xfe, 0x80, 0x19, 0xff }, { 0xbd, 0xae, 0x93, 0xff },
            { 0x8e, 0xc0, 0x7c, 0xff }, { 0xfe, 0x80, 0x19, 0xff },
            { 0xb8, 0xbb, 0x26, 0xff }, { 0xd3, 0x86, 0x9b, 0xff },
            { 0x83, 0xa5, 0x98, 0xff }, { 0xeb, 0xdb, 0xb2, 0xff },
            { 0x83, 0xa5, 0x98, 0xff }, { 0x83, 0xa5, 0x98, 0xff },
            { 0xfb, 0x49, 0x34, 0xff }, { 0xfb, 0x49, 0x34, 0xff },
        },
        .ansi = {
            0xff282828u, 0xffcc241du, 0xff98971au, 0xffd79921u,
            0xff458588u, 0xffb16286u, 0xff689d6au, 0xffa89984u,
            0xff928374u, 0xfffb4934u, 0xffb8bb26u, 0xfffabd2fu,
            0xff83a598u, 0xffd3869bu, 0xff8ec07cu, 0xffebdbb2u,
        },
    },
    {
        .name = "Nord",
        .dark = true,
        .bg = { 0x2e, 0x34, 0x40, 0xff },
        .surface = { 0x27, 0x2c, 0x36, 0xff },
        .panel = { 0x23, 0x28, 0x31, 0xff },
        .elevated = { 0x3b, 0x42, 0x52, 0xff },
        .border = { 0x3e, 0x46, 0x56, 0xff },
        .fg = { 0xec, 0xef, 0xf4, 0xff },
        .fg_muted = { 0x81, 0x8d, 0xa4, 0xff },
        .accent = { 0x88, 0xc0, 0xd0, 0xff },
        .accent_hover = { 0x9c, 0xd1, 0xe0, 0xff },
        .accent_fg = { 0x23, 0x28, 0x31, 0xff },
        .hover = { 0x35, 0x3c, 0x4a, 0xff },
        .active = { 0x3f, 0x47, 0x58, 0xff },
        .selection = { 0x43, 0x4c, 0x5e, 0xd0 },
        .find_match = { 0xeb, 0xcb, 0x8b, 0x44 },
        .find_active = { 0xeb, 0xcb, 0x8b, 0x88 },
        .line_active = { 0x36, 0x3d, 0x4b, 0xff },
        .gutter_fg = { 0x58, 0x62, 0x77, 0xff },
        .gutter_active_fg = { 0xd8, 0xde, 0xe9, 0xff },
        .caret = { 0xd8, 0xde, 0xe9, 0xff },
        .error = { 0xbf, 0x61, 0x6a, 0xff },
        .warning = { 0xeb, 0xcb, 0x8b, 0xff },
        .info = { 0x81, 0xa1, 0xc1, 0xff },
        .hint = { 0x88, 0xc0, 0xd0, 0xff },
        .git_added = { 0xa3, 0xbe, 0x8c, 0xff },
        .git_modified = { 0xeb, 0xcb, 0x8b, 0xff },
        .git_deleted = { 0xbf, 0x61, 0x6a, 0xff },
        .whitespace = { 0x43, 0x4c, 0x5e, 0xff },
        .tok = {
            { 0xec, 0xef, 0xf4, 0xff }, { 0x81, 0xa1, 0xc1, 0xff },
            { 0x8f, 0xbc, 0xbb, 0xff }, { 0xa3, 0xbe, 0x8c, 0xff },
            { 0x68, 0x74, 0x8d, 0xff }, { 0xb4, 0x8e, 0xad, 0xff },
            { 0x88, 0xc0, 0xd0, 0xff }, { 0xb4, 0x8e, 0xad, 0xff },
            { 0x81, 0xa1, 0xc1, 0xff }, { 0xd8, 0xde, 0xe9, 0xff },
            { 0x5e, 0x81, 0xac, 0xff }, { 0xd0, 0x87, 0x70, 0xff },
            { 0x88, 0xc0, 0xd0, 0xff }, { 0x81, 0xa1, 0xc1, 0xff },
            { 0x88, 0xc0, 0xd0, 0xff }, { 0xd8, 0xde, 0xe9, 0xff },
            { 0x8f, 0xbc, 0xbb, 0xff }, { 0x8f, 0xbc, 0xbb, 0xff },
            { 0x81, 0xa1, 0xc1, 0xff }, { 0xbf, 0x61, 0x6a, 0xff },
        },
        .ansi = {
            0xff3b4252u, 0xffbf616au, 0xffa3be8cu, 0xffebcb8bu,
            0xff81a1c1u, 0xffb48eadu, 0xff88c0d0u, 0xffe5e9f0u,
            0xff4c566au, 0xffbf616au, 0xffa3be8cu, 0xffebcb8bu,
            0xff81a1c1u, 0xffb48eadu, 0xff8fbcbbu, 0xffeceff4u,
        },
    },
    {
        .name = "High Contrast",
        .dark = true,
        .bg = { 0x00, 0x00, 0x00, 0xff },
        .surface = { 0x0a, 0x0a, 0x0a, 0xff },
        .panel = { 0x05, 0x05, 0x05, 0xff },
        .elevated = { 0x16, 0x16, 0x16, 0xff },
        .border = { 0x6f, 0xc3, 0xdf, 0xff },
        .fg = { 0xff, 0xff, 0xff, 0xff },
        .fg_muted = { 0xc0, 0xc0, 0xc0, 0xff },
        .accent = { 0xff, 0xd7, 0x00, 0xff },
        .accent_hover = { 0xff, 0xea, 0x55, 0xff },
        .accent_fg = { 0x00, 0x00, 0x00, 0xff },
        .hover = { 0x22, 0x22, 0x22, 0xff },
        .active = { 0x33, 0x33, 0x33, 0xff },
        .selection = { 0x26, 0x4f, 0x78, 0xcc },
        .find_match = { 0xff, 0xd7, 0x00, 0x66 },
        .find_active = { 0xff, 0xd7, 0x00, 0xbb },
        .line_active = { 0x14, 0x14, 0x14, 0xff },
        .gutter_fg = { 0xa0, 0xa0, 0xa0, 0xff },
        .gutter_active_fg = { 0xff, 0xff, 0xff, 0xff },
        .caret = { 0xff, 0xff, 0x00, 0xff },
        .error = { 0xff, 0x55, 0x55, 0xff },
        .warning = { 0xff, 0xd7, 0x00, 0xff },
        .info = { 0x6f, 0xc3, 0xdf, 0xff },
        .hint = { 0x00, 0xff, 0xff, 0xff },
        .git_added = { 0x50, 0xfa, 0x7b, 0xff },
        .git_modified = { 0xff, 0xd7, 0x00, 0xff },
        .git_deleted = { 0xff, 0x55, 0x55, 0xff },
        .whitespace = { 0x55, 0x55, 0x55, 0xff },
        .tok = {
            { 0xff, 0xff, 0xff, 0xff }, { 0x6f, 0xc3, 0xdf, 0xff },
            { 0x50, 0xfa, 0x7b, 0xff }, { 0xce, 0x91, 0x78, 0xff },
            { 0x7c, 0xa6, 0x68, 0xff }, { 0xb5, 0xce, 0xa8, 0xff },
            { 0xdc, 0xdc, 0xaa, 0xff }, { 0x56, 0x9c, 0xd6, 0xff },
            { 0xff, 0xff, 0xff, 0xff }, { 0xff, 0xff, 0xff, 0xff },
            { 0xc5, 0x86, 0xc0, 0xff }, { 0xff, 0xd7, 0x00, 0xff },
            { 0x6f, 0xc3, 0xdf, 0xff }, { 0xc5, 0x86, 0xc0, 0xff },
            { 0x6f, 0xc3, 0xdf, 0xff }, { 0x9c, 0xdc, 0xfe, 0xff },
            { 0x9c, 0xdc, 0xfe, 0xff }, { 0x9c, 0xdc, 0xfe, 0xff },
            { 0x56, 0x9c, 0xd6, 0xff }, { 0xff, 0x55, 0x55, 0xff },
        },
        .ansi = {
            0xff000000u, 0xffff5555u, 0xff50fa7bu, 0xffffd700u,
            0xff6fc3dfu, 0xffff79c6u, 0xff00ffffu, 0xffffffffu,
            0xff666666u, 0xffff6e6eu, 0xff69ff94u, 0xffffff77u,
            0xff9adff5u, 0xffff92dfu, 0xff66ffffu, 0xffffffffu,
        },
    },
};

size_t wsap_theme_count(void)
{
    return sizeof(WSAP_THEMES) / sizeof(WSAP_THEMES[0]);
}

const wsap_theme *wsap_theme_at(size_t index)
{
    if (index >= wsap_theme_count()) {
        return NULL;
    }
    return &WSAP_THEMES[index];
}

const wsap_theme *wsap_theme_find(const char *name)
{
    if (name && name[0]) {
        for (size_t i = 0u; i < wsap_theme_count(); i++) {
            if (strcasecmp(WSAP_THEMES[i].name, name) == 0) {
                return &WSAP_THEMES[i];
            }
        }
    }
    return &WSAP_THEMES[0];
}

const wsap_theme *wsap_theme_toggle_mode(const wsap_theme *current)
{
    if (!current || !current->dark) {
        return &WSAP_THEMES[0]; /* One Dark */
    }
    return wsap_theme_find("One Light");
}

static const char *WSAP_IDE_CSS_RULES =
    ".ide-root { flex-direction: column; width: grow; height: grow; background: var(--surface); color: var(--fg); align-items: stretch; }\n"
    ".ide-titlebar { flex-direction: row; align-items: center; width: grow; height: 32px; padding: 0 3px; gap: 1px; background: var(--panel); border-color: var(--border); border-bottom-width: 1px; overflow: hidden; }\n"
    ".ide-menu-strip { flex-direction: row; align-items: center; gap: 0; min-width: 0; flex-shrink: 1; overflow: hidden; }\n"
    ".ide-title-crumb { color: var(--muted); width: grow; min-width: 0; padding-left: 0; overflow: hidden; }\n"
    ".ide-menu-btn { flex-direction: row; align-items: center; padding: 3px 3px; border-radius: 4px; color: var(--muted); background: transparent; cursor: hand; flex-shrink: 0; transition-duration: 130ms; }\n"
    ".ide-menu-btn:hover { background: var(--control-hover-bg); color: var(--fg); }\n"
    ".ide-menu-btn:active { background: var(--control-active-bg); color: var(--fg); }\n"
    ".ide-title-btn { background: transparent; border-width: 0; color: var(--muted); padding: 2px 3px; border-radius: 4px; flex-shrink: 0; transition-duration: 130ms; }\n"
    ".ide-title-btn:hover { background: var(--control-hover-bg); color: var(--fg); }\n"
    ".ide-title-btn:active { background: var(--control-active-bg); color: var(--fg); }\n"
    ".ide-title-btn:focus-visible { border-color: transparent; }\n"
    ".ide-title-btn.active { background: var(--control-active-bg); color: var(--accent); }\n"
    ".ide-body { flex-direction: row; height: grow; width: grow; align-items: stretch; }\n"
    ".ide-dock-left { flex-direction: row; height: grow; background: var(--panel); align-items: stretch; }\n"
    ".ide-settings-nav { flex-direction: column; width: 200px; height: grow; background: var(--surface); border-color: var(--border); border-right-width: 1px; align-items: stretch; padding: 10px 0; gap: 2px; }\n"
    ".ide-settings-nav-title { color: var(--muted); padding: 4px 14px 8px 14px; font-size: 11px; flex-shrink: 0; }\n"
    ".ide-settings-nav-item { flex-direction: row; align-items: center; justify-content: flex-start; width: grow; min-height: 30px; padding: 5px 14px; background: transparent; color: var(--muted); border-width: 0; border-left-width: 2px; border-color: transparent; border-radius: 0; cursor: hand; flex-shrink: 0; transition-duration: 120ms; }\n"
    ".ide-settings-nav-item:hover { background: var(--control-hover-bg); color: var(--fg); }\n"
    ".ide-settings-nav-item:active { background: var(--control-active-bg); color: var(--fg); }\n"
    ".ide-settings-nav-item:focus-visible { border-color: var(--accent); }\n"
    ".ide-settings-nav-item.active { background: var(--control-active-bg); color: var(--fg); border-color: var(--accent); }\n"
    ".ide-settings-nav-item.active:hover { background: var(--control-active-bg); color: var(--fg); border-color: var(--accent); }\n"
    ".ide-settings-hdr { flex-direction: row; align-items: center; justify-content: space-between; width: grow; min-height: 52px; padding: 10px 28px; gap: 16px; background: var(--panel); border-color: var(--border); border-bottom-width: 1px; flex-shrink: 0; }\n"
    ".ide-settings-hdr-meta { flex-direction: column; align-items: stretch; width: grow; gap: 2px; }\n"
    ".ide-settings-hdr-title { color: var(--fg); font-size: 15px; flex-shrink: 0; }\n"
    ".ide-settings-hdr-sub { color: var(--muted); font-size: 12px; flex-shrink: 0; }\n"
    ".ide-settings-hdr-actions { flex-direction: row; align-items: center; gap: 8px; flex-shrink: 0; }\n"
    ".ide-settings-content { flex-direction: column; width: grow; height: grow; overflow-y: auto; align-items: stretch; padding: 12px 28px 28px 28px; gap: 2px; background: var(--editor-bg); }\n"
    ".ide-settings-section { color: var(--muted); padding: 16px 0 6px 0; font-size: 11px; flex-shrink: 0; }\n"
    ".ide-settings-row { flex-direction: row; align-items: center; justify-content: space-between; width: grow; min-height: 50px; padding: 12px 0; gap: 20px; border-width: 0; border-bottom-width: 1px; border-color: var(--border); flex-shrink: 0; }\n"
    ".ide-settings-info { flex-direction: column; align-items: stretch; width: grow; gap: 3px; }\n"
    ".ide-settings-label { color: var(--fg); flex-shrink: 0; }\n"
    ".ide-settings-desc { color: var(--muted); font-size: 12px; flex-shrink: 0; }\n"
    ".ide-settings-ctrl { flex-direction: row; align-items: center; gap: 8px; flex-shrink: 0; }\n"
    ".ide-settings-list-row { flex-direction: row; align-items: center; width: grow; min-height: 32px; padding: 6px 0; gap: 10px; color: var(--fg); border-width: 0; border-bottom-width: 1px; border-color: var(--border); flex-shrink: 0; }\n"
    ".ide-stepper { flex-direction: row; align-items: center; gap: 0; border-width: 1px; border-color: var(--border); border-radius: 5px; background: var(--surface); }\n"
    ".ide-stepper-btn { flex-direction: row; align-items: center; justify-content: center; border-width: 0; border-radius: 4px; background: transparent; color: var(--fg); padding: 4px 10px; min-width: 28px; cursor: hand; transition-duration: 110ms; }\n"
    ".ide-stepper-btn:hover { background: var(--control-hover-bg); }\n"
    ".ide-stepper-btn:active { background: var(--control-active-bg); }\n"
    ".ide-stepper-val { flex-direction: row; align-items: center; justify-content: center; color: var(--fg); min-width: 48px; padding: 0 8px; }\n"
    ".ide-seg-group { flex-direction: row; align-items: center; gap: 2px; padding: 2px; border-width: 1px; border-color: var(--border); border-radius: 5px; background: var(--surface); }\n"
    ".ide-seg-btn { flex-direction: row; align-items: center; justify-content: center; border-width: 0; border-radius: 4px; padding: 4px 10px; background: transparent; color: var(--muted); cursor: hand; transition-duration: 120ms; }\n"
    ".ide-seg-btn:hover { background: var(--control-hover-bg); color: var(--fg); }\n"
    ".ide-seg-btn:active { background: var(--control-active-bg); color: var(--fg); }\n"
    ".ide-seg-btn.active { background: var(--accent); color: var(--accent-fg); }\n"
    ".ide-seg-btn.active:hover { background: var(--accent-hover); color: var(--accent-fg); }\n"
    ".ide-dock-right { flex-direction: row; height: grow; background: var(--panel); align-items: stretch; }\n"
    ".ide-dock-bottom { flex-direction: column; width: grow; background: var(--panel); align-items: stretch; }\n"
    ".ide-sash-left { width: 4px; height: grow; background: transparent; border-color: var(--border); border-right-width: 1px; cursor: col-resize; transition-duration: 140ms; }\n"
    ".ide-sash-left:hover, .ide-sash-left:active { background: var(--accent); border-color: var(--accent); }\n"
    ".ide-sash-right { width: 4px; height: grow; background: transparent; border-color: var(--border); border-left-width: 1px; cursor: col-resize; transition-duration: 140ms; }\n"
    ".ide-sash-right:hover, .ide-sash-right:active { background: var(--accent); border-color: var(--accent); }\n"
    ".ide-sash-bottom { height: 4px; width: grow; background: transparent; border-color: var(--border); border-top-width: 1px; cursor: row-resize; transition-duration: 140ms; }\n"
    ".ide-sash-bottom:hover, .ide-sash-bottom:active { background: var(--accent); border-color: var(--accent); }\n"
    ".ide-split-sash-h { width: 4px; height: grow; background: transparent; border-color: var(--border); border-right-width: 1px; cursor: col-resize; transition-duration: 140ms; }\n"
    ".ide-split-sash-h:hover, .ide-split-sash-h:active { background: var(--accent); border-color: var(--accent); }\n"
    ".ide-split-sash-v { height: 4px; width: grow; background: transparent; border-color: var(--border); border-bottom-width: 1px; cursor: row-resize; transition-duration: 140ms; }\n"
    ".ide-split-sash-v:hover, .ide-split-sash-v:active { background: var(--accent); border-color: var(--accent); }\n"
    ".ide-dock-header { flex-direction: row; align-items: center; width: grow; height: 28px; padding: 0 6px; gap: 2px; background: var(--panel); border-color: var(--border); border-bottom-width: 1px; }\n"
    ".ide-dock-tab { flex-direction: row; align-items: center; height: 27px; background: transparent; border-bottom-width: 2px; border-color: transparent; color: var(--muted); padding: 0 6px; border-radius: 0; cursor: hand; transition-duration: 130ms; }\n"
    ".ide-dock-tab:hover { color: var(--fg); background: var(--control-hover-bg); }\n"
    ".ide-dock-tab:active { color: var(--fg); background: var(--control-active-bg); }\n"
    ".ide-dock-tab.active { color: var(--fg); border-color: transparent; }\n"
    ".ide-dock-action { flex-direction: row; align-items: center; justify-content: center; height: 22px; padding: 0 6px; background: transparent; border-width: 0; color: var(--muted); border-radius: 4px; cursor: hand; transition-duration: 120ms; }\n"
    ".ide-dock-action:hover { background: var(--control-hover-bg); color: var(--fg); }\n"
    ".ide-dock-action:active { background: var(--control-active-bg); color: var(--fg); }\n"
    ".ide-term-tabs { flex-direction: row; align-items: center; width: grow; height: 26px; padding: 0 6px; gap: 2px; background: var(--surface); border-color: var(--border); border-bottom-width: 1px; overflow-x: auto; }\n"
    ".ide-term-tab { flex-direction: row; align-items: center; height: 25px; padding: 0 6px 0 8px; gap: 5px; background: transparent; color: var(--muted); border-bottom-width: 2px; border-color: transparent; border-radius: 0; cursor: hand; transition-duration: 130ms; }\n"
    ".ide-term-tab:hover { background: var(--control-hover-bg); color: var(--fg); }\n"
    ".ide-term-tab:active { background: var(--control-active-bg); color: var(--fg); }\n"
    ".ide-term-tab.active { background: var(--panel); color: var(--fg); border-color: var(--accent); }\n"
    ".ide-term-tab-close { background: transparent; border-width: 0; color: var(--muted); opacity: 1; padding: 0 3px; border-radius: 3px; cursor: hand; transition-duration: 115ms; }\n"
    ".ide-term-tab-close:hover { background: var(--danger); color: var(--accent-fg); }\n"
    ".ide-term-tab-close:active { opacity: 0.8; }\n"
    ".ide-center { flex-direction: column; width: grow; height: grow; align-items: stretch; background: var(--editor-bg); }\n"
    ".ide-panes { flex-direction: row; width: grow; height: grow; align-items: stretch; }\n"
    ".ide-pane-col { flex-direction: column; width: grow; height: grow; align-items: stretch; }\n"
    ".ide-pane-row { flex-direction: row; width: grow; height: grow; align-items: stretch; }\n"
    ".ide-pane { flex-direction: column; width: grow; height: grow; align-items: stretch; background: var(--editor-bg); border-color: var(--border); border-right-width: 1px; }\n"
    ".ide-pane-tabs { flex-direction: row; align-items: center; width: grow; height: 30px; padding: 0 4px; gap: 2px; background: var(--panel); border-color: var(--border); border-bottom-width: 1px; overflow-x: auto; }\n"
    ".ide-tab { flex-direction: row; align-items: center; gap: 6px; height: 29px; padding: 0 8px 0 10px; background: transparent; color: var(--muted); border-bottom-width: 2px; border-color: transparent; border-radius: 0; cursor: hand; transition-duration: 130ms; }\n"
    ".ide-tab:hover { background: var(--control-hover-bg); color: var(--fg); }\n"
    ".ide-tab:active { background: var(--control-active-bg); color: var(--fg); }\n"
    ".ide-tab.active { background: var(--editor-bg); color: var(--fg); border-color: var(--accent); }\n"
    ".ide-tab-close { background: transparent; border-width: 0; color: var(--muted); opacity: 1; padding: 0 4px; border-radius: 3px; transition-duration: 120ms; }\n"
    ".ide-tab-close:hover { background: var(--danger); color: var(--accent-fg); }\n"
    ".ide-tab-close:active { opacity: 0.8; }\n"
    ".ide-tab-dirty { width: 8px; height: 8px; margin-left: 2px; margin-right: 2px; border-radius: 4px; background: transparent; flex-shrink: 0; }\n"
    ".ide-breadcrumbs { flex-direction: row; align-items: center; width: grow; height: 24px; padding: 0 10px; gap: 2px; background: var(--editor-bg); border-color: var(--border); border-bottom-width: 1px; overflow-x: auto; }\n"
    ".ide-crumb { flex-direction: row; align-items: center; gap: 4px; height: 20px; padding: 0 5px; border-radius: 3px; background: transparent; color: var(--muted); cursor: hand; transition-duration: 120ms; }\n"
    ".ide-crumb:hover { background: var(--control-hover-bg); color: var(--fg); }\n"
    ".ide-crumb:active { background: var(--control-active-bg); color: var(--fg); }\n"
    ".ide-crumb.active { color: var(--fg); }\n"
    ".ide-crumb.active:hover { background: var(--control-hover-bg); color: var(--fg); }\n"
    ".ide-crumb.active:active { background: var(--control-active-bg); color: var(--fg); }\n"
    ".ide-crumb-sep { color: var(--muted); opacity: 0.65; padding: 0 1px; }\n"
    ".ide-pane-content { flex-direction: column; width: grow; height: grow; align-items: stretch; background: var(--editor-bg); }\n"
    ".wsap-editor { width: grow; height: grow; }\n"
    ".wsap-terminal { width: grow; height: grow; }\n"
    ".wsap-md-view { width: grow; height: grow; }\n"
    ".wsap-img-view { width: grow; height: grow; }\n"
    ".wsap-table-view { width: grow; height: grow; }\n"
    ".wsap-notebook-view { width: grow; height: grow; }\n"
    ".wsap-git-graph { width: grow; height: grow; }\n"
    ".ide-search-bar { flex-direction: column; align-items: stretch; width: grow; padding: 4px 8px; gap: 4px; background: var(--surface); border-color: var(--border); border-width: 0; border-bottom-width: 1px; flex-shrink: 0; }\n"
    ".ide-search-row { flex-direction: row; align-items: center; width: grow; gap: 4px; flex-shrink: 0; }\n"
    ".ide-search-bar .text-input { min-width: 12ch; width: grow; }\n"
    ".ide-search-opt { flex-direction: row; align-items: center; justify-content: center; height: 22px; padding: 0 6px; background: transparent; border-width: 1px; border-color: transparent; color: var(--muted); border-radius: 3px; cursor: hand; flex-shrink: 0; transition-duration: 120ms; }\n"
    ".ide-search-opt:hover { background: var(--control-hover-bg); color: var(--fg); }\n"
    ".ide-search-opt:active { background: var(--control-active-bg); color: var(--fg); }\n"
    ".ide-search-opt.active { background: var(--control-active-bg); border-color: var(--accent); color: var(--accent); }\n"
    ".ide-search-count { color: var(--muted); padding: 0 6px; flex-shrink: 0; font-size: 12px; }\n"
    ".ide-scroll-list { flex-direction: column; width: grow; height: grow; overflow-y: auto; align-items: stretch; padding: 2px 0; }\n"
    ".ide-row { flex-direction: row; align-items: center; justify-content: flex-start; width: grow; padding: 3px 10px; gap: 6px; background: transparent; color: var(--fg); border-left-width: 2px; border-color: transparent; transition-duration: 120ms; }\n"
    ".ide-row:hover { background: var(--control-hover-bg); }\n"
    ".ide-row:active { background: var(--control-active-bg); }\n"
    ".ide-row.active { background: var(--control-active-bg); border-color: var(--accent); color: var(--fg); }\n"
    ".ide-row-muted { color: var(--muted); }\n"
    ".ide-tree-row { flex-direction: row; align-items: center; justify-content: flex-start; width: grow; min-height: 24px; padding: 0 8px 0 6px; gap: 0; background: transparent; color: var(--fg); border-left-width: 2px; border-color: transparent; cursor: hand; transition-duration: 120ms; }\n"
    ".ide-tree-row:hover { background: var(--control-hover-bg); }\n"
    ".ide-tree-row:active { background: var(--control-active-bg); }\n"
    ".ide-tree-row.active { background: var(--control-active-bg); border-color: var(--accent); color: var(--fg); }\n"
    ".ide-tree-row.active:hover { background: var(--control-active-bg); border-color: var(--accent); }\n"
    ".ide-tree-hdr { flex-direction: row; align-items: center; width: grow; height: 28px; padding: 0 6px 0 10px; gap: 2px; background: var(--panel); border-color: var(--border); border-bottom-width: 1px; }\n"
    ".ide-tree-title { color: var(--fg); width: grow; }\n"
    ".ide-icon-btn { flex-direction: row; align-items: center; justify-content: center; width: 22px; height: 22px; background: transparent; border-width: 0; color: var(--muted); border-radius: 4px; cursor: hand; transition-duration: 130ms; }\n"
    ".ide-icon-btn:hover { background: var(--control-hover-bg); color: var(--fg); }\n"
    ".ide-icon-btn:active { background: var(--control-active-bg); color: var(--fg); }\n"
    ".ide-icon-btn.active { background: var(--control-active-bg); color: var(--accent); }\n"
    ".ide-tree-guide { width: 14px; height: 24px; border-left-width: 1px; border-color: var(--indent-guide); }\n"
    ".ide-tree-chev { flex-direction: row; align-items: center; justify-content: center; width: 14px; height: 24px; }\n"
    ".ide-tree-icon-slot { flex-direction: row; align-items: center; justify-content: center; width: 20px; height: 24px; padding-right: 4px; }\n"
    ".ide-tab-icon { flex-direction: row; align-items: center; justify-content: center; width: 16px; height: 16px; }\n"
    ".ide-row-icon { flex-direction: row; align-items: center; justify-content: center; width: 16px; height: 16px; }\n"
    ".ide-tree-label { color: var(--fg); width: grow; }\n"
    ".ide-tree-dir { color: var(--fg); width: grow; }\n"
    ".ide-tree-git-mod { color: var(--git-modified); width: grow; }\n"
    ".ide-tree-git-add { color: var(--git-added); width: grow; }\n"
    ".ide-tree-git-del { color: var(--git-deleted); width: grow; }\n"
    ".ide-tree-badge { color: var(--muted); padding: 0 2px; }\n"
    ".ide-tree-badge-mod { color: var(--git-modified); padding: 0 2px; }\n"
    ".ide-tree-badge-add { color: var(--git-added); padding: 0 2px; }\n"
    ".ide-tree-badge-del { color: var(--git-deleted); padding: 0 2px; }\n"
    ".ide-diag-card { flex-direction: column; align-items: stretch; width: grow; padding: 8px 14px; gap: 4px; background: var(--surface); border-bottom-width: 1px; border-left-width: 3px; border-color: var(--border); cursor: hand; transition-duration: 120ms; }\n"
    ".ide-diag-card:hover { background: var(--control-hover-bg); }\n"
    ".ide-diag-card:active { background: var(--control-active-bg); }\n"
    ".ide-diag-err { border-color: var(--danger); }\n"
    ".ide-diag-wrn { border-color: var(--git-modified); }\n"
    ".ide-diag-info { border-color: var(--accent); }\n"
    ".ide-diag-hint { border-color: var(--hint); }\n"
    ".ide-diag-hdr { flex-direction: row; align-items: center; width: grow; gap: 10px; }\n"
    ".ide-diag-sev-err { color: var(--danger); }\n"
    ".ide-diag-sev-wrn { color: var(--git-modified); }\n"
    ".ide-diag-sev-info { color: var(--accent); }\n"
    ".ide-diag-loc { color: var(--fg); width: grow; }\n"
    ".ide-diag-src { color: var(--muted); }\n"
    ".ide-diag-msg { color: var(--fg); width: grow; }\n"
    ".ide-prob-loc { color: var(--muted); padding-right: 4px; }\n"
    ".ide-diag-code { color: var(--muted); background: var(--panel); padding: 4px 8px; border-radius: 4px; font-family: \"monospace\"; }\n"
    ".ide-statusbar { flex-direction: row; align-items: center; width: grow; height: 24px; padding: 0 6px; gap: 4px; background: var(--panel); border-color: var(--border); border-top-width: 1px; color: var(--muted); overflow: hidden; }\n"
    ".ide-status-left { color: var(--muted); flex-shrink: 0; padding: 0 2px; }\n"
    ".ide-status-spacer { width: grow; min-width: 0; }\n"
    ".ide-status-item { flex-direction: row; align-items: center; gap: 4px; background: transparent; border-width: 0; color: var(--muted); padding: 0 5px; height: 20px; border-radius: 3px; cursor: hand; flex-shrink: 0; transition-duration: 120ms; }\n"
    ".ide-status-item:hover { color: var(--fg); background: var(--control-hover-bg); }\n"
    ".ide-status-item:active { color: var(--fg); background: var(--control-active-bg); }\n"
    ".ide-status-item.active { color: var(--accent); background: var(--control-active-bg); }\n"
    ".ide-modal-backdrop, .ide-overlay-host { background: transparent; border-width: 0; padding: 0; }\n"
    ".ide-overlay { width: 700px; max-height: 460px; background: var(--elevated); border-color: var(--border); border-width: 1px; border-radius: 8px; padding: 10px; gap: 6px; flex-direction: column; align-items: stretch; box-shadow: 0 10px 18px #000000aa; }\n"
    ".ide-picker-row { flex-direction: row; align-items: center; justify-content: flex-start; width: grow; min-height: 26px; padding: 3px 10px; gap: 10px; background: transparent; color: var(--fg); border-left-width: 2px; border-color: transparent; cursor: hand; transition-duration: 110ms; }\n"
    ".ide-picker-row:hover { background: var(--control-hover-bg); }\n"
    ".ide-picker-row:active { background: var(--control-active-bg); }\n"
    ".ide-picker-row.active { background: var(--control-active-bg); border-color: var(--accent); color: var(--fg); }\n"
    ".ide-picker-label { color: var(--fg); width: grow; }\n"
    ".ide-picker-detail { color: var(--muted); }\n"
    ".ide-spacer { width: grow; }\n"
    ".ide-toast { background: var(--elevated); color: var(--fg); border-color: var(--border); border-width: 1px; border-radius: 6px; padding: 6px 14px; box-shadow: 0 4px 14px #00000066; }\n"
    ".ide-which-key { width: 460px; max-height: 280px; background: var(--elevated); color: var(--fg); border-color: var(--border); border-width: 1px; border-radius: 8px; padding: 8px; flex-direction: column; align-items: stretch; gap: 4px; box-shadow: 0 8px 16px #00000099; }\n"
    ".ide-wk-key { width: 120px; color: var(--accent); }\n"
    ".ide-wk-desc { width: grow; color: var(--fg); }\n"
    ".ide-km-key { width: 170px; color: var(--accent); }\n"
    ".ide-km-action { width: grow; color: var(--fg); }\n"
    ".ide-git-badge { width: 18px; color: var(--accent); }\n"
    ".ide-btn-compact { padding: 2px 6px; border-radius: 4px; border-width: 1px; border-color: var(--border); background: var(--control-bg); color: var(--fg); transition-duration: 120ms; }\n"
    ".ide-btn-compact:hover { background: var(--control-hover-bg); }\n"
    ".ide-btn-compact:active { background: var(--control-active-bg); }\n"
    ".ide-btn-accent { padding: 3px 10px; border-radius: 4px; border-width: 0; background: var(--accent); color: var(--accent-fg); opacity: 1; flex-shrink: 0; transition-duration: 120ms; }\n"
    ".ide-btn-accent:hover { background: var(--accent-hover); }\n"
    ".ide-btn-accent:active { opacity: 0.86; }\n"
    ".ide-btn-danger { padding: 3px 10px; border-radius: 4px; border-width: 0; background: var(--danger); color: var(--accent-fg); opacity: 1; flex-shrink: 0; transition-duration: 120ms; }\n"
    ".ide-btn-danger:hover { opacity: 0.92; }\n"
    ".ide-btn-danger:active { opacity: 0.82; }\n"
    ".ide-confirm-actions { flex-direction: row; align-items: center; justify-content: flex-end; width: grow; gap: 8px; padding-top: 8px; flex-shrink: 0; }\n"
    ".ide-section-title { color: var(--muted); padding: 6px 10px 2px 10px; }\n"
    ".ide-empty-state { flex-direction: column; align-items: center; justify-content: center; width: grow; height: grow; gap: 10px; color: var(--muted); }\n"
    ".ide-form-row { flex-direction: row; align-items: center; width: grow; padding: 4px 12px; gap: 10px; }\n"
    ".ide-form-label { width: 180px; color: var(--fg); }\n";

bool wsap_theme_build_css(const wsap_theme *theme,
                          const char *ui_font_family,
                          int ui_font_size_px,
                          wui_tk_css_sheet *out_sheet)
{
    if (!out_sheet) {
        return false;
    }
    if (!theme) {
        theme = &WSAP_THEMES[0];
    }
    const char *family = (ui_font_family && ui_font_family[0])
        ? ui_font_family
        : "Inter, system-ui, sans-serif";
    int fsize = (ui_font_size_px >= 9 && ui_font_size_px <= 36)
        ? ui_font_size_px : 13;

    char bg[10], surface[10], panel[10], elevated[10], border[10], fg[10],
         muted[10], accent[10], accent_hover[10], accent_fg[10], hover[10],
         active[10], sel[10], caret[10], danger[10], git_mod[10], git_add[10],
         git_del[10], hint_c[10], kw_c[10], guide[10];
    fmt_hex(theme->bg, bg);
    fmt_hex(theme->surface, surface);
    fmt_hex(theme->panel, panel);
    fmt_hex(theme->elevated, elevated);
    fmt_hex(theme->border, border);
    fmt_hex(theme->fg, fg);
    fmt_hex(theme->fg_muted, muted);
    fmt_hex(theme->accent, accent);
    fmt_hex(theme->accent_hover, accent_hover);
    fmt_hex(theme->accent_fg, accent_fg);
    fmt_hex(theme->hover, hover);
    fmt_hex(theme->active, active);
    fmt_hex(theme->selection, sel);
    fmt_hex(theme->caret, caret);
    fmt_hex(theme->error, danger);
    fmt_hex(theme->git_modified, git_mod);
    fmt_hex(theme->git_added, git_add);
    fmt_hex(theme->git_deleted, git_del);
    fmt_hex(theme->hint, hint_c);
    fmt_hex(theme->tok[1], kw_c);
    wui_tk_color guide_col = theme->border;
    guide_col.a = theme->dark ? 0x66 : 0x88;
    fmt_hex(guide_col, guide);

    char header[2560];
    int n = snprintf(
        header, sizeof(header),
        ":root {\n"
        "  --editor-bg: %s;\n"
        "  --surface: %s;\n"
        "  --panel: %s;\n"
        "  --elevated: %s;\n"
        "  --border: %s;\n"
        "  --fg: %s;\n"
        "  --muted: %s;\n"
        "  --dim-fg: %s;\n"
        "  --accent: %s;\n"
        "  --accent-hover: %s;\n"
        "  --accent-fg: %s;\n"
        "  --danger: %s;\n"
        "  --danger-fg: %s;\n"
        "  --control-bg: %s;\n"
        "  --control-hover-bg: %s;\n"
        "  --control-active-bg: %s;\n"
        "  --control-hover-fg: %s;\n"
        "  --menu-hover-bg: %s;\n"
        "  --menu-hover-fg: %s;\n"
        "  --selection-bg: %s;\n"
        "  --selection-fg: %s;\n"
        "  --caret-color: %s;\n"
        "  --scrollbar-thumb: %s;\n"
        "  --scrollbar-thumb-hover: %s;\n"
        "  --tab-bg: %s;\n"
        "  --tab-fg: %s;\n"
        "  --tab-hover-bg: %s;\n"
        "  --tab-active-bg: %s;\n"
        "  --tab-active-fg: %s;\n"
        "  --tooltip-bg: %s;\n"
        "  --tooltip-fg: %s;\n"
        "  --tooltip-border: %s;\n"
        "  --git-modified: %s;\n"
        "  --git-added: %s;\n"
        "  --git-deleted: %s;\n"
        "  --hint: %s;\n"
        "  --tok-keyword: %s;\n"
        "  --indent-guide: %s;\n"
        "}\n"
        ".ide-root, .ide-overlay, .ide-which-key, .ide-toast, .context-menu, .menu-list, .menu-item { font-family: \"%s\"; font-size: %dpx; }\n"
        ".menu-item { padding: 3px 10px; }\n",
        bg, surface, panel, elevated, border, fg, muted, muted,
        accent, accent_hover, accent_fg, danger, accent_fg,
        elevated, hover, active, fg, hover, fg, sel, fg, caret,
        muted, fg, panel, muted, hover, bg, fg, elevated, fg, border,
        git_mod, git_add, git_del, hint_c, kw_c, guide,
        family, fsize);
    if (n < 0 || (size_t)n >= sizeof(header)) {
        return false;
    }

    wui_tk_css_sheet base = { 0 };
    wui_tk_css_sheet extra = { 0 };
    if (wui_tk_css_init_default(&base) != WUI_TK_OK) {
        return false;
    }
    size_t rules_len = strlen(WSAP_IDE_CSS_RULES);
    size_t total = (size_t)n + 1u + rules_len + 1u;
    char *buf = malloc(total);
    if (!buf) {
        wui_tk_css_sheet_destroy(&base);
        return false;
    }
    memcpy(buf, header, (size_t)n);
    buf[n] = '\n';
    memcpy(buf + n + 1, WSAP_IDE_CSS_RULES, rules_len);
    buf[n + 1 + rules_len] = '\0';

    bool ok = wui_tk_css_parse_deferred(&extra, wui_tk_str_from(buf, (size_t)n + 1u + rules_len),
                                        NULL, NULL) == WUI_TK_OK &&
              wui_tk_css_sheet_append(&base, &extra) == WUI_TK_OK;
    free(buf);
    wui_tk_css_sheet_destroy(&extra);
    if (!ok) {
        wui_tk_css_sheet_destroy(&base);
        return false;
    }
    wui_tk_css_sheet_destroy(out_sheet);
    *out_sheet = base;
    return true;
}

void wsap_theme_fill_vtcore(const wsap_theme *theme,
                            struct wsap_vtcore_theme *out)
{
    if (!out) {
        return;
    }
    wsap_vtcore_theme_default(out);
    if (!theme) {
        theme = &WSAP_THEMES[0];
    }
    out->fg = wui_tk_color_to_argb32(theme->fg);
    out->bg = wui_tk_color_to_argb32(theme->panel);
    out->cursor = wui_tk_color_to_argb32(theme->caret);
    for (int i = 0; i < 16; i++) {
        out->ansi[i] = theme->ansi[i];
    }
}
