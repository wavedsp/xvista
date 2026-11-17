/************************************************************************
 *
 *  XVista - Current Product
 *
 *  FILE:      CurrentProduct.cpp
 *
 *  PURPOSE:   The only source compiled per executable: CMake builds it
 *             with XVISTA_PRODUCT set to the product that executable is.
 *
 *  Update:    2026.11 XIPV and XVMP products
 *
 ************************************************************************/

#include "Product.h"

#ifndef XVISTA_PRODUCT
#error XVISTA_PRODUCT must be defined by the build (0 XVista, 1 XIPV, 2 XVMP).
#endif

namespace xvista {
const Product& Product::current()
{
    return forId(static_cast<ProductId>(XVISTA_PRODUCT));
}
} // namespace xvista
