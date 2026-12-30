defmodule Probe.Tools do
  alias Probe.Other
  @moduledoc "shipThreeBatchFive in a string"

  def shipThreeBatchFive(value) when is_integer(value) do
    if value > 0, do: value + 1
  end

  defp quietProbe, do: 1

  def batchFiveCaller(value) do
    value |> shipThreeBatchFive()
    Probe.Tools.shipThreeBatchFive(value)
  end
end
