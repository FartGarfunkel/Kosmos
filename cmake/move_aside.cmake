# cmake -DFILE=<path> -P move_aside.cmake: renames FILE to FILE.old if it exists (Windows hosts, before a link).
# A running editor keeps kosmos.exe and kosmos_engine.dll open; Windows lets them be renamed but not overwritten, so the
# new build links next to the running one and the editor restarts into it (app.cpp).
if(EXISTS "${FILE}")
  file(REMOVE "${FILE}.old")
  file(RENAME "${FILE}" "${FILE}.old" RESULT err)
  if(err)
    message(STATUS "move_aside: ${FILE} stays (${err})")
  endif()
endif()
