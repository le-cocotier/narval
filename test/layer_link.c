/**
 * @file layer_link.c
 * @brief Links a library of narval's lower layers by itself (see meson.build).
 * @details Built once per library with the whole library and the ones below it linked in (link_whole) and
 * nothing else: a library that uses a function or a global of a layer above it ends up with an undefined
 * reference here, so the build fails. tools/check_layers.sh checks the includes, this checks the linking.
 */

int main(void)
{
    return 0;
}
