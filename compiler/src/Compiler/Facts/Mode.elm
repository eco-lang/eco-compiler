module Compiler.Facts.Mode exposing (refusal, modeFor)

{-| Says in which builds facts are kept for the next build (`names.facts`).

@docs refusal, modeFor

-}

import Compiler.Config as Config
import Compiler.Pipeline.KeptOutput as KeptOutput


{-| Returns why a build with these settings keeps no facts, in one word for the `--stats` line, or `Nothing` when it
does.

Facts are for a build that leaves work out. So a build that keeps none is one that must do all of it:

  - one that checks or reports something, or shuffles an order, for which `KeptOutput.refusalOf` has the reason;
  - one without lambda sets, as in dev mode, where the monomorphizer alone takes longer than what could be left out;
  - one with a pass whose result for one function depends on the whole program in a way that no stored row covers:
      - `arityRaise` raises a function or not by how the whole program calls it;
      - `cafMemo.hoist.enabled` names a computation that several functions share after all of them (constant data is named
        after what it is, so `constData` is no reason);
      - `cafMemo.dedupe` merges equal constants, whoever made them;
      - `cse.enabled` asks of every function that is called whether it is pure;
      - borrow inference takes what it finds of a function from those that it calls and those that call it. It is among the reports of
        `KeptOutput`;
  - one that does not inline, which is of no use to anyone but tests.

-}
refusal : Config.EcoConfig -> Maybe String
refusal config =
    if config.names.facts == Config.FactsOff then
        Just "facts-off"

    else if not config.incremental then
        Just "incremental-off"

    else
        case KeptOutput.refusalOf config of
            Just reason ->
                Just reason

            Nothing ->
                if not config.mono.lss.enabled then
                    Just "no-lambda-sets"

                else if config.inline.arityRaise then
                    Just "arity-raising"

                else if config.cafMemo.hoist.enabled then
                    Just "full-hoisting"

                else if config.cafMemo.dedupe then
                    Just "constant-dedupe"

                else if config.cse.enabled then
                    Just "general-cse"

                else if not (config.inline.postMono && config.inline.pruneDead) then
                    Just "no-inlining"

                else
                    Nothing


{-| Returns `names.facts`, or `FactsOff` when `refusal` has a reason.
-}
modeFor : Config.EcoConfig -> Config.FactsUse
modeFor config =
    if refusal config == Nothing then
        config.names.facts

    else
        Config.FactsOff
