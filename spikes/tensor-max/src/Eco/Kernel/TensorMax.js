/*

import Elm.Kernel.Scheduler exposing (fail)
import Elm.Kernel.Utils exposing (Tuple2)

*/

// Tensor.Graph's kernel on JavaScript (plans/eco-0.3.0-elm-explorations-13-tensor-max-study.md): MAX is
// native only (Route 1), so `run` fails with kind 0, which Tensor.Graph turns into `MaxUnavailable`. The
// native kernel is ../../../native/TensorMaxExports.cpp.

var _TensorMax_run = F2(function(ops, inputs)
{
	return __Scheduler_fail(__Utils_Tuple2(0, 'native only'));
});
