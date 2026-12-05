cmake_minimum_required(VERSION 3.20)
project(BlueBirdPackageConsumer LANGUAGES C)

find_package(BlueBird CONFIG REQUIRED)

add_executable(bluebird_package_consumer main.c)
target_link_libraries(bluebird_package_consumer PRIVATE BlueBird::bluebird)

enable_testing()
add_test(NAME bluebird_package_consumer COMMAND bluebird_package_consumer)
