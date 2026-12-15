# 功能：按目录名生成独立程序，复用框架的应用入口。
# 职责：派生产品只在本目录的 add_executable 中追加自己的 .cpp 源文件。
get_filename_component(product_target "${CMAKE_CURRENT_SOURCE_DIR}" NAME)
add_executable(${product_target} product.cpp)
target_link_libraries(${product_target} PRIVATE embfw_app)
