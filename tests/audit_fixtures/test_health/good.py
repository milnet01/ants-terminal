# Lines the test_health rule MUST NOT match (ANTS-6896): a model's fit
# method is not a focused test.
def check_model(model, features, labels):
    model.fit(features, labels)
    return model.score(features, labels)
