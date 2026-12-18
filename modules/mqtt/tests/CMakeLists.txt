add_unit_test(CRITERION LIBTEST TARGET test_mqtt_source DEPENDS mqtt eclipse-paho-mqtt-c::paho-mqtt3cs
              INCLUDES "${CMAKE_CURRENT_SOURCE_DIR}/../source" "${CMAKE_CURRENT_SOURCE_DIR}/..")
