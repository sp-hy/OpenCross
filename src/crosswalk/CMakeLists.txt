add_library(oc_crosswalk STATIC
  snapshot.h
  snapshot.cpp
  json_escape.h
  server.h
  server.cpp
)
target_link_libraries(oc_crosswalk PUBLIC oc_core PRIVATE oc_net)
if(WIN32)
  target_link_libraries(oc_crosswalk PRIVATE ws2_32)
endif()
