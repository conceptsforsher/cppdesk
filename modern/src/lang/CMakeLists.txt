# SPDX-License-Identifier: AGPL-3.0-only
add_library(rustdesk_lang_modern STATIC
    lang.cpp
    ar.cpp az.cpp be.cpp bg.cpp bn.cpp
    ca.cpp cn.cpp cs.cpp da.cpp de.cpp
    el.cpp en.cpp eo.cpp es.cpp et.cpp
    eu.cpp fa.cpp fi.cpp fr.cpp ge.cpp
    gl.cpp gu.cpp he.cpp hi.cpp hr.cpp
    hu.cpp id.cpp it.cpp ja.cpp ko.cpp
    kz.cpp lt.cpp lv.cpp ml.cpp nb.cpp
    nl.cpp pl.cpp pt_BR.cpp pt_PT.cpp ro.cpp
    ru.cpp sc.cpp sk.cpp sl.cpp sq.cpp
    sr.cpp sv.cpp ta.cpp th.cpp tr.cpp
    tw.cpp uk.cpp ur.cpp vi.cpp
)
target_include_directories(rustdesk_lang_modern PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/../../include")
target_link_libraries(rustdesk_lang_modern PUBLIC hbb_common_modern)
