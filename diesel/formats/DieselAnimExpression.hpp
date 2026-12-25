#ifndef PETROLENGINE_DIESEL_ANIM_EXPRESSION_HPP
#define PETROLENGINE_DIESEL_ANIM_EXPRESSION_HPP

namespace diesel {

// Compiles Diesel animation expression source into the neutral animation::AnimExpression program
// and installs it into the neutral compiler seam. Idempotent; call before decoding animation
// definitions/states or evaluating expressions.
void registerDieselAnimExpressionCompiler();

} // namespace diesel

#endif
