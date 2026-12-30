# ANTS-5734 ship 3 (ruby): a definition and a call of shipThreeProbe.
def shipThreeProbe
end

def rubyCaller
  shipThreeProbe()
end

def batch_ready?
  batch_ready
end

def batch_ready
  batch_ready?
  Probe.batch_ready?
end
