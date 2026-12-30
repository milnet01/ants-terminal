package Probe::Tools;
use strict;
use Probe::Other;

sub shipThreeBatchFive {
    my ($value) = @_;
    return $value + 1;
}

sub batchFiveCaller {
    my $total = shipThreeBatchFive(2);
    Probe::Tools::shipThreeBatchFive(3);
    $self->shipThreeBatchFive(4);
    return &shipThreeBatchFive(5);
}

package Probe::Child;

sub viaParent {
    my ($self) = @_;
    return $self->SUPER::shipThreeBatchFive(6);
}

1;
